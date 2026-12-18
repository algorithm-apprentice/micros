#include "micros/bootstrap_memory.h"
#include "micros/work_observation.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "kernel/memory/frame_ownership_internal.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"

extern const unsigned char __kernel_start[];
extern const unsigned char __kernel_end[];

static bool kernel_physical_bounds(uint64_t *phys_start_out, uint64_t *phys_end_out)
{
    uint64_t va_start = (uintptr_t)__kernel_start;
    uint64_t va_end = (uintptr_t)__kernel_end;
    uint64_t size;

    if (va_end <= va_start) {
        return false;
    }
    size = va_end - va_start;
    if (!micros_kernel_physmap_pa_is_valid(micros_kernel_phys_base, size)) {
        return false;
    }
    *phys_start_out = micros_kernel_phys_base;
    *phys_end_out = micros_kernel_phys_base + size;
    return true;
}

static struct micros_frame_allocator bootstrap_allocator;
static struct micros_frame_ownership bootstrap_ownership;
static struct micros_memory_window_summary bootstrap_memory_summary;
static bool ownership_runtime_ready;

static bool range_end(
    uint64_t base,
    uint64_t size,
    uint64_t *end
)
{
    if (size == 0 || size > UINT64_MAX - base) {
        return false;
    }
    *end = base + size;
    return true;
}

static bool ranges_intersect(
    uint64_t left_base,
    uint64_t left_end,
    uint64_t right_base,
    uint64_t right_end
)
{
    return left_base < right_end && right_base < left_end;
}

static bool fdt_memory_union_covers(
    const struct micros_fdt_memory_map *memory_map,
    uint64_t base,
    uint64_t end
)
{
    uint64_t cursor = base;

    while (cursor < end) {
        uint64_t furthest = cursor;
        size_t index;

        for (
            index = 0;
            index < memory_map->memory_range_count;
            ++index
        ) {
            uint64_t range_end_address;
            const struct micros_fdt_range *range =
                &memory_map->memory_ranges[index];

            if (
                !range_end(range->base, range->size, &range_end_address)
                || range->base > cursor
                || range_end_address <= cursor
            ) {
                continue;
            }
            if (range_end_address > furthest) {
                furthest = range_end_address;
            }
        }
        if (furthest == cursor) {
            return false;
        }
        cursor = furthest;
    }
    return true;
}

static bool intersects_fdt_reservations(
    const struct micros_fdt_memory_map *memory_map,
    uint64_t base,
    uint64_t end
)
{
    size_t index;

    for (
        index = 0;
        index < memory_map->reservation_range_count;
        ++index
    ) {
        uint64_t reservation_end;
        const struct micros_fdt_range *range =
            &memory_map->reservation_ranges[index];

        if (
            !range_end(range->base, range->size, &reservation_end)
            || ranges_intersect(base, end, range->base, reservation_end)
        ) {
            return true;
        }
    }
    for (
        index = 0;
        index < memory_map->reserved_memory_range_count;
        ++index
    ) {
        uint64_t reservation_end;
        const struct micros_fdt_range *range =
            &memory_map->reserved_memory_ranges[index];

        if (
            !range_end(range->base, range->size, &reservation_end)
            || ranges_intersect(base, end, range->base, reservation_end)
        ) {
            return true;
        }
    }
    return false;
}

#if defined(MICROS_BUILD_FRAME_ALLOCATOR_TEST)
static bool managed_frame_is_allowed(
    const struct micros_fdt_memory_map *memory_map,
    uint64_t physical_address
)
{
    uint64_t frame_end;
    uint64_t kernel_phys_start;
    uint64_t kernel_phys_end;

    return (
        kernel_physical_bounds(&kernel_phys_start, &kernel_phys_end)
        && physical_address >= MICROS_FRAME_SIZE
        && range_end(
            physical_address,
            MICROS_FRAME_SIZE,
            &frame_end
        )
        && !ranges_intersect(
            physical_address,
            frame_end,
            kernel_phys_start,
            kernel_phys_end
        )
        && fdt_memory_union_covers(
            memory_map,
            physical_address,
            frame_end
        )
        && !intersects_fdt_reservations(
            memory_map,
            physical_address,
            frame_end
        )
    );
}
#endif

static uint64_t bootstrap_bitmap_word_count(uint64_t word)
{
    uint64_t count = 0;

    while (word != 0) {
        word &= word - UINT64_C(1);
        ++count;
    }
    return count;
}

static bool bootstrap_bitmap_is_valid(bool require_all_free)
{
    uint64_t allocated_count = 0;
    size_t word_index;

    for (
        word_index = 0;
        word_index < MICROS_FRAME_ALLOCATOR_BITMAP_WORDS;
        ++word_index
    ) {
        uint64_t word = bootstrap_allocator.allocated_bitmap[word_index];
        uint64_t word_base = (uint64_t)word_index * 64;
        uint64_t active_mask = 0;
        uint64_t prefix_mask = 0;

        if (word_base < bootstrap_allocator.managed_frame_count) {
            uint64_t bits = bootstrap_allocator.managed_frame_count - word_base;

            active_mask = bits >= 64
                ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
        }
        if (word_base < bootstrap_allocator.allocation_cursor) {
            uint64_t bits = bootstrap_allocator.allocation_cursor - word_base;

            prefix_mask = bits >= 64
                ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
        }
        if ((word & ~active_mask) != 0 || (word & prefix_mask) != prefix_mask) {
            return false;
        }
        allocated_count += bootstrap_bitmap_word_count(word & active_mask);
    }
    return (
        allocated_count
            == (
                bootstrap_allocator.managed_frame_count
                - bootstrap_allocator.free_frame_count
            )
        && (!require_all_free || allocated_count == 0)
    );
}

static bool bootstrap_ranges_are_valid(
    const struct micros_fdt_memory_map *memory_map
)
{
    uint64_t expected_bitmap_offset = 0;
    uint64_t previous_end = 0;
    uint64_t kernel_phys_start = 0;
    uint64_t kernel_phys_end = 0;
    size_t index;

    if (!kernel_physical_bounds(&kernel_phys_start, &kernel_phys_end)) {
        return false;
    }

    for (
        index = 0;
        index < MICROS_FRAME_ALLOCATOR_MAX_MANAGED_RANGES;
        ++index
    ) {
        const struct micros_managed_frame_range *range =
            &bootstrap_allocator.managed_ranges[index];
        uint64_t range_size;
        uint64_t end;

        if (index >= bootstrap_allocator.managed_range_count) {
            if (range->base != 0 || range->frame_count != 0 || range->bitmap_offset != 0) {
                return false;
            }
            continue;
        }
        if (
            range->frame_count == 0
            || range->frame_count
                > bootstrap_allocator.managed_frame_count - expected_bitmap_offset
            || range->frame_count > UINT64_MAX / MICROS_FRAME_SIZE
        ) {
            return false;
        }
        range_size = range->frame_count * MICROS_FRAME_SIZE;
        if (
            !range_end(range->base, range_size, &end)
            || (range->base & (MICROS_FRAME_SIZE - 1)) != 0
            || range->bitmap_offset != expected_bitmap_offset
            || (index != 0 && range->base < previous_end)
            || !fdt_memory_union_covers(
                memory_map,
                range->base,
                end
            )
            || intersects_fdt_reservations(
                memory_map,
                range->base,
                end
            )
            || range->base < MICROS_FRAME_SIZE
            || end > MICROS_KERNEL_PHYSMAP_SIZE
            || ranges_intersect(range->base, end, kernel_phys_start, kernel_phys_end)
        ) {
            return false;
        }
        expected_bitmap_offset += range->frame_count;
        previous_end = end;
    }
    if (expected_bitmap_offset != bootstrap_allocator.managed_frame_count) {
        return false;
    }
    for (
        index = bootstrap_allocator.memory_range_count;
        index < MICROS_FRAME_ALLOCATOR_MAX_MEMORY_RANGES;
        ++index
    ) {
        const struct micros_physical_range *range = &bootstrap_allocator.memory_ranges[index];

        if (range->base != 0 || range->size != 0) {
            return false;
        }
    }
    for (
        index = bootstrap_allocator.reserved_range_count;
        index < MICROS_FRAME_ALLOCATOR_MAX_RESERVED_RANGES;
        ++index
    ) {
        const struct micros_physical_range *range = &bootstrap_allocator.reserved_ranges[index];

        if (range->base != 0 || range->size != 0) {
            return false;
        }
    }
    return true;
}

static bool bootstrap_state_is_valid(
    const struct micros_fdt_memory_map *memory_map,
    bool require_all_free
)
{
    if (
        memory_map == NULL
        || memory_map->memory_range_count == 0
        || memory_map->memory_range_count > MICROS_FDT_MAX_MEMORY_RANGES
        || memory_map->reservation_range_count > MICROS_FDT_MAX_RESERVATION_RANGES
        || memory_map->reserved_memory_range_count > MICROS_FDT_MAX_RESERVED_MEMORY_RANGES
        || !bootstrap_allocator.initialized
        || bootstrap_allocator.memory_range_count == 0
        || bootstrap_allocator.memory_range_count > MICROS_FRAME_ALLOCATOR_MAX_MEMORY_RANGES
        || bootstrap_allocator.reserved_range_count > MICROS_FRAME_ALLOCATOR_MAX_RESERVED_RANGES
        || bootstrap_allocator.managed_range_count == 0
        || bootstrap_allocator.managed_range_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_RANGES
        || bootstrap_allocator.managed_frame_count == 0
        || bootstrap_allocator.managed_frame_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
        || bootstrap_allocator.free_frame_count > bootstrap_allocator.managed_frame_count
        || bootstrap_allocator.allocation_cursor > bootstrap_allocator.managed_frame_count
    ) {
        return false;
    }
    return bootstrap_ranges_are_valid(memory_map)
        && bootstrap_bitmap_is_valid(require_all_free);
}

enum micros_frame_allocator_error micros_bootstrap_memory_initialize(
    const struct micros_fdt_memory_map *memory_map
)
{
    struct micros_physical_range
        memory_ranges[MICROS_FRAME_ALLOCATOR_MAX_MEMORY_RANGES];
    struct micros_physical_range
        reserved_ranges[MICROS_FRAME_ALLOCATOR_MAX_RESERVED_RANGES];
    size_t memory_index;
    size_t reserved_count = 0;
    enum micros_frame_allocator_error error;

    if (memory_map == NULL) {
        return MICROS_FRAME_ALLOCATOR_ERROR_ARGUMENT;
    }
    if (
        memory_map->memory_range_count
            > MICROS_FRAME_ALLOCATOR_MAX_MEMORY_RANGES
        || memory_map->reservation_range_count
            > MICROS_FDT_MAX_RESERVATION_RANGES
        || memory_map->reserved_memory_range_count
            > MICROS_FDT_MAX_RESERVED_MEMORY_RANGES
    ) {
        return MICROS_FRAME_ALLOCATOR_ERROR_CAPACITY;
    }

    for (
        memory_index = 0;
        memory_index < memory_map->memory_range_count;
        ++memory_index
    ) {
        memory_ranges[memory_index].base =
            memory_map->memory_ranges[memory_index].base;
        memory_ranges[memory_index].size =
            memory_map->memory_ranges[memory_index].size;
    }
    for (
        memory_index = 0;
        memory_index < memory_map->reservation_range_count;
        ++memory_index
    ) {
        reserved_ranges[reserved_count].base =
            memory_map->reservation_ranges[memory_index].base;
        reserved_ranges[reserved_count].size =
            memory_map->reservation_ranges[memory_index].size;
        ++reserved_count;
    }
    for (
        memory_index = 0;
        memory_index < memory_map->reserved_memory_range_count;
        ++memory_index
    ) {
        reserved_ranges[reserved_count].base =
            memory_map->reserved_memory_ranges[memory_index].base;
        reserved_ranges[reserved_count].size =
            memory_map->reserved_memory_ranges[memory_index].size;
        ++reserved_count;
    }
    {
        uint64_t kernel_phys_start = 0;
        uint64_t kernel_phys_end = 0;

        if (
            reserved_count + 2U > MICROS_FRAME_ALLOCATOR_MAX_RESERVED_RANGES
            || !kernel_physical_bounds(&kernel_phys_start, &kernel_phys_end)
        ) {
            return MICROS_FRAME_ALLOCATOR_ERROR_CAPACITY;
        }
        reserved_ranges[reserved_count].base = 0U;
        reserved_ranges[reserved_count].size = MICROS_FRAME_SIZE;
        ++reserved_count;
        reserved_ranges[reserved_count].base = kernel_phys_start;
        reserved_ranges[reserved_count].size = kernel_phys_end - kernel_phys_start;
        ++reserved_count;
    }

    {
        struct micros_physical_range
            windowed_ranges[MICROS_FRAME_ALLOCATOR_MAX_MEMORY_RANGES];
        size_t windowed_count = 0;
        struct micros_memory_window_summary summary = {0, 0, 0};

        error = micros_frame_allocator_window_ranges(
            memory_ranges,
            memory_map->memory_range_count,
            reserved_ranges,
            reserved_count,
            MICROS_KERNEL_PHYSMAP_SIZE,
            MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES,
            windowed_ranges,
            &windowed_count,
            &summary
        );
        if (error != MICROS_FRAME_ALLOCATOR_OK) {
            return error;
        }
        error = micros_frame_allocator_initialize(
            &bootstrap_allocator,
            windowed_ranges,
            windowed_count,
            reserved_ranges,
            reserved_count
        );
        if (error != MICROS_FRAME_ALLOCATOR_OK) {
            return error;
        }
        bootstrap_memory_summary = summary;
    }
    if (!bootstrap_state_is_valid(memory_map, true)) {
        bootstrap_allocator.initialized = false;
        return MICROS_FRAME_ALLOCATOR_ERROR_INVARIANT;
    }
    return MICROS_FRAME_ALLOCATOR_OK;
}

const struct micros_frame_allocator *micros_bootstrap_frame_allocator(void)
{
    if (!bootstrap_allocator.initialized) {
        return NULL;
    }
    return &bootstrap_allocator;
}

const struct micros_memory_window_summary *micros_bootstrap_memory_summary(void)
{
    if (!bootstrap_allocator.initialized) {
        return NULL;
    }
    return &bootstrap_memory_summary;
}

static bool ownership_mutation_is_allowed(void)
{
    return (
        ownership_runtime_ready
        && !riscv_irq_is_enabled()
    );
}

static bool owner_is_process_bound(struct micros_frame_owner owner)
{
    return (
        owner.kind == MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.kind == MICROS_FRAME_OWNER_PROCESS_USER
        || owner.kind == MICROS_FRAME_OWNER_VM_WIRED
        || owner.kind == MICROS_FRAME_OWNER_VM_HIDDEN
    );
}

static enum micros_frame_ownership_error validate_process_owners(
    const struct micros_kernel_objects *objects
)
{
    const struct micros_kernel_objects *authoritative_objects =
        micros_kernel_object_runtime_registry();
    uint64_t frame_index;

    if (
        objects == NULL
        || authoritative_objects == NULL
        || objects != authoritative_objects
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    if (
        micros_kernel_objects_validate(objects)
            != MICROS_KERNEL_OBJECT_OK
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    for (
        frame_index = 0;
        frame_index < bootstrap_ownership.managed_frame_count;
        ++frame_index
    ) {
        struct micros_frame_owner owner =
            bootstrap_ownership.owners[frame_index];
        const struct micros_process *process;

        if (!owner_is_process_bound(owner)) {
            continue;
        }
        if (
            micros_process_resolve(
                objects,
                (struct micros_process_handle){
                    owner.slot,
                    owner.generation,
                },
                &process
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
        }
    }
    return MICROS_FRAME_OWNERSHIP_OK;
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_validate_metadata(
    const struct micros_kernel_objects *objects
)
{
#ifdef MICROS_TEST_BOOTSTRAP_COMMAND_COUNTS
    MICROS_TEST_WORK_HIT("boot02-owner-runtime", MICROS_WORK_OWNER_KERNEL_MEMORY,
                         MICROS_WORK_KIND_INDEX_PROBE, 1);
#endif
    const struct micros_kernel_objects *authoritative_objects;
    enum micros_frame_ownership_error error;

    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (riscv_irq_is_enabled()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    error = micros_frame_ownership_validate_metadata(&bootstrap_ownership);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    authoritative_objects = micros_kernel_object_runtime_registry();
    if (
        objects == NULL
        || authoritative_objects == NULL
        || objects != authoritative_objects
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT;
    }
    return MICROS_FRAME_OWNERSHIP_OK;
}

static enum micros_frame_ownership_error validate_active_process_owners(
    const struct micros_kernel_objects *objects
)
{
    uint64_t frame_index;

    for (
        frame_index = 0;
        frame_index < bootstrap_ownership.managed_frame_count;
        ++frame_index
    ) {
        struct micros_frame_owner owner =
            bootstrap_ownership.owners[frame_index];
        const struct micros_process *process;

        if (!owner_is_process_bound(owner)) {
            continue;
        }
        if (
            micros_process_resolve(
                objects,
                (struct micros_process_handle){owner.slot, owner.generation},
                &process
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
        }
    }
    return MICROS_FRAME_OWNERSHIP_OK;
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_initialize(void)
{
    enum micros_frame_ownership_error error;

    if (riscv_irq_is_enabled()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    error = micros_frame_ownership_initialize(
        &bootstrap_ownership,
        &bootstrap_allocator
    );
    if (error == MICROS_FRAME_OWNERSHIP_OK) {
        error = micros_frame_ownership_validate(
            &bootstrap_ownership
        );
    }
    if (error == MICROS_FRAME_OWNERSHIP_OK) {
        ownership_runtime_ready = true;
    }
    return error;
}

const struct micros_frame_ownership *
micros_frame_ownership_runtime_ledger(void)
{
    if (!ownership_runtime_ready) {
        return NULL;
    }
    return &bootstrap_ownership;
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_allocate(
    struct micros_frame_owner owner,
    uint64_t *physical_address
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_allocate(
        &bootstrap_ownership,
        owner,
        physical_address
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_release(
    struct micros_frame_owner expected_owner,
    uint64_t physical_address
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_release(
        &bootstrap_ownership,
        expected_owner,
        physical_address
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_prepare_handoff(
    uint64_t physical_address,
    struct micros_frame_owner expected_owner,
    enum micros_frame_handoff_target target
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_prepare_handoff(
        &bootstrap_ownership,
        physical_address,
        expected_owner,
        target
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_prepare_wired_process_user_set(
    const struct micros_frame_selection *selection
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_prepare_wired_process_user_set(
        &bootstrap_ownership,
        selection
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_release_process_set(
    struct micros_process_handle process,
    const struct micros_frame_selection *selection
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_release_process_set(
        &bootstrap_ownership,
        process,
        selection
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_complete_handoff(
    const struct micros_kernel_objects *objects
)
{
    enum micros_frame_ownership_error error;

    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    error = micros_frame_ownership_runtime_validate_metadata(objects);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    error = validate_active_process_owners(objects);
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    return micros_frame_ownership_complete_handoff(
        &bootstrap_ownership
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_validate(
    const struct micros_kernel_objects *objects
)
{
    enum micros_frame_ownership_error error;

    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (riscv_irq_is_enabled()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    error = micros_frame_ownership_validate(
        &bootstrap_ownership
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return error;
    }
    return validate_process_owners(objects);
}

static void require_vm_ownership_commit(
    const char *reason
)
{
    if (!ownership_mutation_is_allowed()) {
        MICROS_PANIC(0, reason);
    }
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_claim_preflight(
    uint64_t physical_address,
    struct micros_frame_vm_claim_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_claim_preflight(
        &bootstrap_ownership,
        physical_address,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_claim_commit_prevalidated(
    const struct micros_frame_vm_claim_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-claim-commit");
    micros_frame_ownership_vm_claim_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_release_transferable_preflight(
    const uint64_t *physical_addresses,
    size_t physical_address_count,
    struct micros_frame_vm_transferable_release_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_release_transferable_preflight(
        &bootstrap_ownership,
        physical_addresses,
        physical_address_count,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_release_transferable_commit_prevalidated(
    const struct micros_frame_vm_transferable_release_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-rollback-commit");
    micros_frame_ownership_vm_release_transferable_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_freeze_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_freeze_preflight(
        &bootstrap_ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_freeze_commit_prevalidated(
    const struct micros_frame_vm_freeze_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-freeze-commit");
    micros_frame_ownership_vm_freeze_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_fork_clone_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_freeze_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_fork_clone_preflight(
        &bootstrap_ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_fork_clone_commit_prevalidated(
    const struct micros_frame_vm_freeze_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-fork-clone-commit");
    micros_frame_ownership_vm_fork_clone_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_release_process_preflight(
    struct micros_process_handle process,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_release_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_release_process_preflight(
        &bootstrap_ownership,
        process,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_release_process_commit_prevalidated(
    const struct micros_frame_vm_process_release_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-release-commit");
    micros_frame_ownership_vm_release_process_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_vm_rebind_process_preflight(
    struct micros_process_handle from_process,
    struct micros_process_handle to_process,
    uint32_t expected_to_frame_count,
    const uint64_t *data_physical_addresses,
    size_t data_physical_address_count,
    const uint64_t
        table_physical_addresses[MICROS_VM_LOAD_PAGE_TABLE_FRAME_COUNT],
    struct micros_frame_vm_process_rebind_plan *plan
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (!ownership_mutation_is_allowed()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    return micros_frame_ownership_vm_rebind_process_preflight(
        &bootstrap_ownership,
        from_process,
        to_process,
        expected_to_frame_count,
        data_physical_addresses,
        data_physical_address_count,
        table_physical_addresses,
        plan
    );
}

void
micros_frame_ownership_runtime_vm_rebind_process_commit_prevalidated(
    const struct micros_frame_vm_process_rebind_plan *plan
)
{
    require_vm_ownership_commit("vm-owner-rebind-commit");
    micros_frame_ownership_vm_rebind_process_commit_prevalidated(
        &bootstrap_ownership,
        plan
    );
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_file_page_preflight(
    struct micros_process_handle process, uint64_t physical, bool install, uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed()
        || !micros_frame_process_handle_is_valid(process) || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (install) {
        if (owner.kind != MICROS_FRAME_OWNER_FREE || ownership->allocator->free_frame_count == 0
            || !micros_frame_ownership_index_can_insert(ownership, process.slot, frame, 1)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
    } else if (owner.kind != MICROS_FRAME_OWNER_VM_WIRED || owner.slot != process.slot
        || owner.generation != process.generation || ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED] == 0
        || !micros_frame_ownership_index_can_remove(ownership, frame)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_file_page_commit(
    struct micros_process_handle process, uint64_t index, bool install
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-file-page-owner");
    if (install) {
        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){
            process.generation, process.slot, MICROS_FRAME_OWNER_VM_WIRED, 0,
        };
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, index);
        --ownership->allocator->free_frame_count;
        ++ownership->owned_frame_count;
        ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    } else {
        micros_frame_ownership_index_remove_prevalidated(ownership, index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){0};
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        ++ownership->allocator->free_frame_count;
        --ownership->owned_frame_count;
        --ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    }
}

static bool dynamic_page_transition_is_allowed(
    enum micros_frame_owner_kind from_kind,
    enum micros_frame_owner_kind to_kind
)
{
    return (from_kind == MICROS_FRAME_OWNER_FREE && to_kind == MICROS_FRAME_OWNER_VM_WIRED)
        || (from_kind == MICROS_FRAME_OWNER_FREE && to_kind == MICROS_FRAME_OWNER_VM_HIDDEN)
        || (from_kind == MICROS_FRAME_OWNER_VM_WIRED && to_kind == MICROS_FRAME_OWNER_VM_HIDDEN)
        || (from_kind == MICROS_FRAME_OWNER_VM_HIDDEN && to_kind == MICROS_FRAME_OWNER_VM_WIRED)
        || (from_kind == MICROS_FRAME_OWNER_VM_WIRED && to_kind == MICROS_FRAME_OWNER_FREE)
        || (from_kind == MICROS_FRAME_OWNER_VM_HIDDEN && to_kind == MICROS_FRAME_OWNER_FREE);
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_dynamic_table_preflight(
    struct micros_process_handle process, uint64_t physical, bool install, uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed()
        || !micros_frame_process_handle_is_valid(process) || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (install) {
        if (owner.kind != MICROS_FRAME_OWNER_FREE || ownership->allocator->free_frame_count == 0
            || !micros_frame_ownership_index_can_insert(ownership, process.slot, frame, 1)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
    } else if (owner.kind != MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE || owner.slot != process.slot
        || owner.generation != process.generation
        || ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE] == 0
        || !micros_frame_ownership_index_can_remove(ownership, frame)) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_dynamic_table_commit(
    struct micros_process_handle process, uint64_t index, bool install
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-dynamic-table-owner");
    if (install) {
        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){
            process.generation, process.slot, MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE, 0,
        };
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, index);
        --ownership->allocator->free_frame_count;
        ++ownership->owned_frame_count;
        ++ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE];
    } else {
        micros_frame_ownership_index_remove_prevalidated(ownership, index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){0};
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        ++ownership->allocator->free_frame_count;
        --ownership->owned_frame_count;
        --ownership->owner_counts[MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE];
    }
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_dynamic_page_preflight(
    struct micros_process_handle process,
    uint64_t physical,
    enum micros_frame_owner_kind from_kind,
    enum micros_frame_owner_kind to_kind,
    uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed()
        || !micros_frame_process_handle_is_valid(process)
        || !dynamic_page_transition_is_allowed(from_kind, to_kind)
        || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (from_kind == MICROS_FRAME_OWNER_FREE) {
        if (owner.kind != MICROS_FRAME_OWNER_FREE || ownership->allocator->free_frame_count == 0
            || !micros_frame_ownership_index_can_insert(ownership, process.slot, frame, 1)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
    } else {
        if (owner.kind != (uint8_t)from_kind || owner.slot != process.slot
            || owner.generation != process.generation
            || ownership->owner_counts[from_kind] == 0) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
        if (to_kind == MICROS_FRAME_OWNER_FREE
            && !micros_frame_ownership_index_can_remove(ownership, frame)) {
            return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
        }
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_dynamic_page_commit(
    struct micros_process_handle process,
    uint64_t index,
    enum micros_frame_owner_kind from_kind,
    enum micros_frame_owner_kind to_kind
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-dynamic-page-owner");
    if (from_kind == MICROS_FRAME_OWNER_FREE) {
        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){
            process.generation, process.slot, (uint8_t)to_kind, 0,
        };
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, index);
        --ownership->allocator->free_frame_count;
        ++ownership->owned_frame_count;
        ++ownership->owner_counts[to_kind];
    } else if (to_kind == MICROS_FRAME_OWNER_FREE) {
        micros_frame_ownership_index_remove_prevalidated(ownership, index);
        micros_frame_ownership_allocator_mark_free(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){0};
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        ++ownership->allocator->free_frame_count;
        --ownership->owned_frame_count;
        --ownership->owner_counts[from_kind];
    } else {
        /* Same process owner, only kind changes (VM_WIRED <-> VM_HIDDEN). */
        ownership->owners[index].kind = (uint8_t)to_kind;
        --ownership->owner_counts[from_kind];
        ++ownership->owner_counts[to_kind];
    }
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_share_preflight(
    struct micros_process_handle parent,
    uint64_t physical,
    bool mapped,
    uint64_t *index,
    bool *promoted_from_private
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_owner_kind expected_private =
        mapped ? MICROS_FRAME_OWNER_VM_WIRED : MICROS_FRAME_OWNER_VM_HIDDEN;
    enum micros_frame_ownership_error result;

    if (
        !ownership_runtime_ready
        || !ownership_mutation_is_allowed()
        || !micros_frame_process_handle_is_valid(parent)
        || index == NULL
        || promoted_from_private == NULL
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        owner.kind == (uint8_t)expected_private
        && owner.slot == parent.slot
        && owner.generation == parent.generation
        && owner.reserved == 0
    ) {
        if (
            ownership->owner_counts[expected_private] == 0
            || !micros_frame_ownership_index_can_remove(ownership, frame)
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
        }
        *index = frame;
        *promoted_from_private = true;
        return MICROS_FRAME_OWNERSHIP_OK;
    }
    if (
        owner.kind == MICROS_FRAME_OWNER_VM_SHARED
        && owner.slot == 0
        && owner.generation >= 1
        && owner.generation < UINT32_MAX
        && owner.reserved == 0
    ) {
        *index = frame;
        *promoted_from_private = false;
        return MICROS_FRAME_OWNERSHIP_OK;
    }
    return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
}

void micros_frame_ownership_runtime_shared_share_commit(
    uint64_t index,
    bool promoted_from_private,
    bool was_mapped
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-shared-share");
    if (promoted_from_private) {
        enum micros_frame_owner_kind old_kind =
            was_mapped ? MICROS_FRAME_OWNER_VM_WIRED : MICROS_FRAME_OWNER_VM_HIDDEN;

        micros_frame_ownership_index_remove_prevalidated(ownership, index);
        ownership->owners[index] = (struct micros_frame_owner){
            2, 0, MICROS_FRAME_OWNER_VM_SHARED, 0,
        };
        --ownership->owner_counts[old_kind];
        ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_SHARED];
    } else {
        ++ownership->owners[index].generation;
    }
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_release_preflight(
    uint64_t physical,
    uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed() || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        (owner.kind != MICROS_FRAME_OWNER_VM_SHARED
         && owner.kind != MICROS_FRAME_OWNER_VM_SHARED_RW)
        || owner.slot != 0
        || owner.generation == 0
        || owner.reserved != 0
        || ownership->owner_counts[owner.kind] == 0
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_shared_release_commit(
    uint64_t index
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;
    uint8_t old_kind = ownership->owners[index].kind;

    require_vm_ownership_commit("vm-shared-release");
    if (ownership->owners[index].generation > 1) {
        --ownership->owners[index].generation;
    } else {
        micros_frame_ownership_allocator_mark_free(ownership->allocator, index);
        ownership->owners[index] = (struct micros_frame_owner){0};
        ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
        ++ownership->allocator->free_frame_count;
        --ownership->owned_frame_count;
        --ownership->owner_counts[old_kind];
    }
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_split_preflight(
    struct micros_process_handle target,
    uint64_t old_physical,
    uint64_t new_physical,
    uint64_t *old_index,
    uint64_t *new_index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner old_owner;
    struct micros_frame_owner new_owner;
    uint64_t o_frame;
    uint64_t n_frame;
    enum micros_frame_ownership_error result;

    if (
        !ownership_runtime_ready
        || !ownership_mutation_is_allowed()
        || !micros_frame_process_handle_is_valid(target)
        || old_index == NULL
        || new_index == NULL
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, old_physical, &o_frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, o_frame, &old_owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        old_owner.kind != MICROS_FRAME_OWNER_VM_SHARED
        || old_owner.slot != 0
        || old_owner.generation == 0
        || old_owner.reserved != 0
        || ownership->owner_counts[MICROS_FRAME_OWNER_VM_SHARED] == 0
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    if (new_physical == old_physical) {
        if (
            old_owner.generation != 1
            || !micros_frame_ownership_index_can_insert(ownership, target.slot, o_frame, 1)
        ) {
            return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
        }
        *old_index = o_frame;
        *new_index = o_frame;
        return MICROS_FRAME_OWNERSHIP_OK;
    }
    if (old_owner.generation < 2) {
        return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, new_physical, &n_frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (n_frame == o_frame) {
        return MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION;
    }
    result = micros_frame_ownership_selected_record(ownership, n_frame, &new_owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        new_owner.kind != MICROS_FRAME_OWNER_FREE
        || ownership->allocator->free_frame_count == 0
        || !micros_frame_ownership_index_can_insert(ownership, target.slot, n_frame, 1)
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *old_index = o_frame;
    *new_index = n_frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_shared_split_commit(
    struct micros_process_handle target,
    uint64_t old_index,
    uint64_t new_index
)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-shared-split");
    if (old_index == new_index) {
        ownership->owners[old_index] = (struct micros_frame_owner){
            target.generation, target.slot, MICROS_FRAME_OWNER_VM_WIRED, 0,
        };
        micros_frame_ownership_index_insert_prevalidated(ownership, old_index);
        --ownership->owner_counts[MICROS_FRAME_OWNER_VM_SHARED];
        ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    } else {
        --ownership->owners[old_index].generation;
        micros_frame_ownership_allocator_mark_allocated(ownership->allocator, new_index);
        ownership->owners[new_index] = (struct micros_frame_owner){
            target.generation, target.slot, MICROS_FRAME_OWNER_VM_WIRED, 0,
        };
        ownership->handoff_targets[new_index] = MICROS_FRAME_HANDOFF_NONE;
        micros_frame_ownership_index_insert_prevalidated(ownership, new_index);
        --ownership->allocator->free_frame_count;
        ++ownership->owned_frame_count;
        ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_WIRED];
    }
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_rw_create_preflight(
    uint64_t physical,
    uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed() || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        owner.kind != MICROS_FRAME_OWNER_FREE
        || ownership->allocator->free_frame_count == 0
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_shared_rw_create_commit(uint64_t index)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-shared-rw-create");
    micros_frame_ownership_allocator_mark_allocated(ownership->allocator, index);
    /* Initial generation = 2: one reference for the VM shared object + one for the initial mapping. */
    ownership->owners[index] = (struct micros_frame_owner){
        2, 0, MICROS_FRAME_OWNER_VM_SHARED_RW, 0,
    };
    ownership->handoff_targets[index] = MICROS_FRAME_HANDOFF_NONE;
    --ownership->allocator->free_frame_count;
    ++ownership->owned_frame_count;
    ++ownership->owner_counts[MICROS_FRAME_OWNER_VM_SHARED_RW];
}

enum micros_frame_ownership_error micros_frame_ownership_runtime_shared_rw_attach_preflight(
    uint64_t physical,
    uint64_t *index
)
{
    const struct micros_frame_ownership *ownership = &bootstrap_ownership;
    struct micros_frame_owner owner;
    uint64_t frame;
    enum micros_frame_ownership_error result;

    if (!ownership_runtime_ready || !ownership_mutation_is_allowed() || index == NULL) {
        return MICROS_FRAME_OWNERSHIP_ERROR_INVARIANT;
    }
    result = micros_frame_ownership_vm_transition_preflight(ownership);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_physical_address_to_index(ownership, physical, &frame);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    result = micros_frame_ownership_selected_record(ownership, frame, &owner);
    if (result != MICROS_FRAME_OWNERSHIP_OK) {
        return result;
    }
    if (
        owner.kind != MICROS_FRAME_OWNER_VM_SHARED_RW
        || owner.slot != 0
        || owner.generation == 0
        || owner.generation == UINT32_MAX
        || owner.reserved != 0
        || ownership->owner_counts[MICROS_FRAME_OWNER_VM_SHARED_RW] == 0
    ) {
        return MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER;
    }
    *index = frame;
    return MICROS_FRAME_OWNERSHIP_OK;
}

void micros_frame_ownership_runtime_shared_rw_attach_commit(uint64_t index)
{
    struct micros_frame_ownership *ownership = &bootstrap_ownership;

    require_vm_ownership_commit("vm-shared-rw-attach");
    ++ownership->owners[index].generation;
}

enum micros_frame_ownership_error
micros_frame_ownership_runtime_rotate_process_generation(
    struct micros_process_handle old_process,
    uint32_t new_generation
)
{
    if (!ownership_runtime_ready) {
        return MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED;
    }
    if (riscv_irq_is_enabled()) {
        return MICROS_FRAME_OWNERSHIP_ERROR_PHASE;
    }
    return micros_frame_ownership_rotate_process_generation(
        &bootstrap_ownership, old_process, new_generation
    );
}

enum micros_kernel_object_error
micros_frame_ownership_runtime_release_process(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process
)
{
    const struct micros_process *resolved_process;
    uint64_t owned_frame_count;
    enum micros_frame_ownership_error ownership_error;
    enum micros_kernel_object_error object_error;

    if (objects == NULL) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    if (!ownership_runtime_ready) {
        return MICROS_KERNEL_OBJECT_ERROR_NOT_INITIALIZED;
    }
    if (riscv_irq_is_enabled()) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    if (
        objects
        != micros_kernel_object_runtime_registry()
    ) {
        return MICROS_KERNEL_OBJECT_ERROR_ARGUMENT;
    }
    ownership_error = micros_frame_ownership_runtime_validate_metadata(
        objects
    );
    if (ownership_error != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    object_error = micros_process_resolve(
        objects,
        process,
        &resolved_process
    );
    if (object_error != MICROS_KERNEL_OBJECT_OK) {
        return object_error;
    }
    ownership_error = micros_frame_ownership_count_process(
        &bootstrap_ownership,
        process,
        &owned_frame_count
    );
    if (ownership_error != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_KERNEL_OBJECT_ERROR_INVARIANT;
    }
    if (owned_frame_count != 0) {
        return MICROS_KERNEL_OBJECT_ERROR_STATE;
    }
    return micros_process_release(objects, process);
}

#ifdef MICROS_BUILD_FRAME_ALLOCATOR_TEST
bool micros_bootstrap_memory_run_self_test(
    const struct micros_fdt_memory_map *memory_map
)
{
    const struct micros_frame_ownership *ledger =
        micros_frame_ownership_runtime_ledger();
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    struct micros_frame_owner temporary;
    uint64_t frames[4];
    uint64_t reused;
    uint64_t initial_free;
    uint64_t initial_owned;
    uint64_t initial_temporary;
    size_t index;
    static const size_t release_order[] = {1, 3, 0, 2};

    if (
        memory_map == NULL
        || ledger == NULL
        || objects == NULL
        || !bootstrap_state_is_valid(memory_map, false)
        || bootstrap_allocator.free_frame_count < 4
        || micros_frame_owner_make_kernel(
            MICROS_FRAME_OWNER_KERNEL_TEMPORARY,
            &temporary
        ) != MICROS_FRAME_OWNERSHIP_OK
        || micros_frame_ownership_runtime_validate(objects)
            != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return false;
    }
    initial_free = bootstrap_allocator.free_frame_count;
    initial_owned = ledger->owned_frame_count;
    initial_temporary =
        ledger->owner_counts[MICROS_FRAME_OWNER_KERNEL_TEMPORARY];

    for (index = 0; index < 4; ++index) {
        if (
            micros_frame_ownership_runtime_allocate(
                temporary,
                &frames[index]
            ) != MICROS_FRAME_OWNERSHIP_OK
            || !managed_frame_is_allowed(memory_map, frames[index])
            || (
                index != 0
                && frames[index - 1] >= frames[index]
            )
        ) {
            return false;
        }
    }
    for (index = 0; index < 4; ++index) {
        if (
            micros_frame_ownership_runtime_release(
                temporary,
                frames[release_order[index]]
            ) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return false;
        }
    }
    if (
        bootstrap_allocator.free_frame_count != initial_free
        || ledger->owned_frame_count != initial_owned
        || ledger->owner_counts[
            MICROS_FRAME_OWNER_KERNEL_TEMPORARY
        ] != initial_temporary
    ) {
        return false;
    }
    if (
        micros_frame_ownership_runtime_allocate(temporary, &reused)
            != MICROS_FRAME_OWNERSHIP_OK
        || reused != frames[0]
        || micros_frame_ownership_runtime_release(temporary, reused)
            != MICROS_FRAME_OWNERSHIP_OK
        || bootstrap_allocator.free_frame_count != initial_free
        || ledger->owned_frame_count != initial_owned
        || ledger->owner_counts[
            MICROS_FRAME_OWNER_KERNEL_TEMPORARY
        ] != initial_temporary
    ) {
        return false;
    }
    return (
        bootstrap_state_is_valid(memory_map, false)
        && micros_frame_ownership_runtime_validate(objects)
            == MICROS_FRAME_OWNERSHIP_OK
    );
}
#endif
