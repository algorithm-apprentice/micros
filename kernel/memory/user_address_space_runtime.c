#include "kernel/memory/user_address_space_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "kernel/memory/frame_ownership_internal.h"
#include "kernel/smp/smp_runtime.h"
#include "micros/frame_allocator.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"

static struct micros_frame_selection reachable_selection;
static struct micros_frame_selection release_selection;
static uint8_t scratch_mode;

#ifdef MICROS_BUILD_USER_ADDRESS_SPACE_TEST
static size_t test_fail_after_allocations = SIZE_MAX;
static size_t test_successful_allocations;
#endif

_Static_assert(sizeof(reachable_selection.bitmap) * 8 == MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES,
               "reachability bitmap must cover every managed frame");
_Static_assert(sizeof(release_selection.bitmap) * 8 == MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES,
               "release bitmap must cover every managed frame");

static void clear_scratch_bitmap(uint64_t *bitmap, size_t word_count) {
    micros_user_address_space_clear_bitmap(bitmap, word_count);
}

#ifdef MICROS_BUILD_USER_ADDRESS_SPACE_TEST
void micros_user_address_space_test_set_allocation_limit(
    size_t successful_allocations
)
{
    test_fail_after_allocations = successful_allocations;
    test_successful_allocations = 0;
}
#endif

uintptr_t micros_user_address_space_runtime_lock(void) {
    return riscv_irq_save();
}

void micros_user_address_space_runtime_unlock(uintptr_t saved_status) {
    riscv_irq_restore(saved_status);
}

enum micros_user_address_space_error
micros_user_address_space_map_object_error(enum micros_kernel_object_error error) {
    switch (error) {
    case MICROS_KERNEL_OBJECT_OK:
        return MICROS_USER_ADDRESS_SPACE_OK;
    case MICROS_KERNEL_OBJECT_ERROR_ARGUMENT:
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    case MICROS_KERNEL_OBJECT_ERROR_NOT_INITIALIZED:
        return MICROS_USER_ADDRESS_SPACE_ERROR_NOT_INITIALIZED;
    case MICROS_KERNEL_OBJECT_ERROR_STALE:
        return MICROS_USER_ADDRESS_SPACE_ERROR_STALE;
    case MICROS_KERNEL_OBJECT_ERROR_STATE:
        return MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
    default:
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
}

enum micros_user_address_space_error
micros_user_address_space_map_ownership_error(enum micros_frame_ownership_error error) {
    switch (error) {
    case MICROS_FRAME_OWNERSHIP_OK:
        return MICROS_USER_ADDRESS_SPACE_OK;
    case MICROS_FRAME_OWNERSHIP_ERROR_ARGUMENT:
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    case MICROS_FRAME_OWNERSHIP_ERROR_NOT_INITIALIZED:
        return MICROS_USER_ADDRESS_SPACE_ERROR_NOT_INITIALIZED;
    case MICROS_FRAME_OWNERSHIP_ERROR_PHASE:
        return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
    case MICROS_FRAME_OWNERSHIP_ERROR_EXHAUSTED:
        return MICROS_USER_ADDRESS_SPACE_ERROR_ALLOCATION;
    case MICROS_FRAME_OWNERSHIP_ERROR_WRONG_OWNER:
    case MICROS_FRAME_OWNERSHIP_ERROR_OWNER:
    case MICROS_FRAME_OWNERSHIP_ERROR_NOT_ALLOCATED:
    case MICROS_FRAME_OWNERSHIP_ERROR_TRANSITION:
        return MICROS_USER_ADDRESS_SPACE_ERROR_OWNERSHIP;
    default:
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
}

enum micros_user_address_space_error
micros_user_address_space_allocate_owned_frame(
    struct micros_frame_owner owner,
    uint64_t *physical_address
)
{
    enum micros_frame_ownership_error error;

#ifdef MICROS_BUILD_USER_ADDRESS_SPACE_TEST
    if (test_successful_allocations >= test_fail_after_allocations) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ALLOCATION;
    }
#endif
    error = micros_frame_ownership_runtime_allocate(
        owner,
        physical_address
    );
    if (error != MICROS_FRAME_OWNERSHIP_OK) {
        return micros_user_address_space_map_ownership_error(error);
    }
#ifdef MICROS_BUILD_USER_ADDRESS_SPACE_TEST
    ++test_successful_allocations;
#endif
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_runtime_require_bootstrap(
    struct micros_user_address_space_runtime_view *view) {
    const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    const struct micros_kernel_address_space_report *kernel_report =
        micros_kernel_address_space_report();

    if (view == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (ledger == NULL || objects == NULL || kernel_report == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_NOT_INITIALIZED;
    }
    if (ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    *view = (struct micros_user_address_space_runtime_view){
        .ledger = ledger,
        .objects = objects,
        .kernel_report = kernel_report,
        .ownership_phase = ledger->phase,
    };
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_runtime_require_read(
    struct micros_user_address_space_runtime_view *view) {
    const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    const struct micros_kernel_address_space_report *kernel_report =
        micros_kernel_address_space_report();
    if (view == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (ledger == NULL || objects == NULL || kernel_report == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_NOT_INITIALIZED;
    }
    if (ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_BOOTSTRAP &&
        ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PHASE;
    }
    *view = (struct micros_user_address_space_runtime_view){
        .ledger = ledger,
        .objects = objects,
        .kernel_report = kernel_report,
        .ownership_phase = ledger->phase,
    };
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_runtime_resolve_process(
    struct micros_user_address_space_runtime_view *view, struct micros_process_handle process,
    bool require_root, const struct micros_process **resolved) {
    const struct micros_process *observed;
    enum micros_user_address_space_error error;

    if (view == NULL || view->objects == NULL || resolved == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    error = micros_user_address_space_map_object_error(
        micros_process_resolve(view->objects, process, &observed));
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        return error;
    }
    if (require_root && observed->address_space_root == 0) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
    }
    view->process = observed;
    view->process_handle = process;
    view->process_root = observed->address_space_root;
    *resolved = observed;
    return MICROS_USER_ADDRESS_SPACE_OK;
}

static enum micros_user_address_space_error scratch_request_error(
    const struct micros_user_address_space_runtime_view *view,
    struct micros_user_address_space_scratch_lease *lease
)
{
    if (view == NULL || lease == NULL || view->ledger == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE
        && scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_FULL
        && scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_BUSY;
    }
    if (riscv_irq_is_enabled() || view->ledger->managed_frame_count == 0 ||
        view->ledger->managed_frame_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    if (reachable_selection.word_count != 0 || reachable_selection.frame_count != 0
        || release_selection.word_count != 0 || release_selection.frame_count != 0) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error
micros_user_address_space_acquire_scratch(const struct micros_user_address_space_runtime_view *view,
                                          struct micros_user_address_space_scratch_lease *lease) {
    size_t word_count;
    enum micros_user_address_space_error error;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    error = scratch_request_error(view, lease);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return error;
    }
    word_count = (size_t)((view->ledger->managed_frame_count + 63) / 64);
    scratch_mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_FULL;
    clear_scratch_bitmap(reachable_selection.bitmap, word_count);
    clear_scratch_bitmap(release_selection.bitmap, word_count);
    *lease = (struct micros_user_address_space_scratch_lease){
        .active = true,
        .mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_FULL,
        .frame_count = view->ledger->managed_frame_count,
        .word_count = word_count,
        .reachable_bitmap = reachable_selection.bitmap,
        .release_bitmap = release_selection.bitmap,
        .reachable_selection = NULL,
        .release_selection = NULL,
    };
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error
micros_user_address_space_acquire_selected_scratch(
    const struct micros_user_address_space_runtime_view *view,
    struct micros_user_address_space_scratch_lease *lease
)
{
    size_t word_count;
    enum micros_user_address_space_error error;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    error = scratch_request_error(view, lease);
    if (error != MICROS_USER_ADDRESS_SPACE_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return error;
    }
    word_count = (size_t)((view->ledger->managed_frame_count + 63) / 64);
    scratch_mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED;
    *lease = (struct micros_user_address_space_scratch_lease){
        .active = true,
        .mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED,
        .frame_count = view->ledger->managed_frame_count,
        .word_count = word_count,
        .reachable_bitmap = reachable_selection.bitmap,
        .release_bitmap = release_selection.bitmap,
        .reachable_selection = &reachable_selection,
        .release_selection = &release_selection,
    };
    return MICROS_USER_ADDRESS_SPACE_OK;
}

void micros_user_address_space_release_scratch(
    struct micros_user_address_space_scratch_lease *lease) {
    const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();

    if (lease == NULL || !lease->active || ledger == NULL || riscv_irq_is_enabled()
        || (scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_FULL
            && scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED)
        || lease->mode != scratch_mode
        || lease->reachable_bitmap != reachable_selection.bitmap
        || lease->release_bitmap != release_selection.bitmap
        || lease->frame_count == 0 || lease->frame_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
        || lease->frame_count != ledger->managed_frame_count
        || lease->word_count != (size_t)((lease->frame_count + 63) / 64)) {
        micros_user_address_space_panic_invariant("user-address-space-scratch-release");
    }
    if (scratch_mode == MICROS_USER_ADDRESS_SPACE_SCRATCH_SELECTED) {
        if (lease->reachable_selection != &reachable_selection || lease->release_selection != &release_selection
            || micros_frame_ownership_check_selection(&reachable_selection, lease->frame_count) != MICROS_FRAME_OWNERSHIP_OK
            || micros_frame_ownership_check_selection(&release_selection, lease->frame_count) != MICROS_FRAME_OWNERSHIP_OK) {
            micros_user_address_space_panic_invariant("user-address-space-scratch-release");
        }
        if (!micros_frame_selection_clear(&reachable_selection) || !micros_frame_selection_clear(&release_selection)) {
            micros_user_address_space_panic_invariant("user-address-space-scratch-release");
        }
    } else {
        if (lease->reachable_selection != NULL || lease->release_selection != NULL
            || reachable_selection.word_count != 0 || reachable_selection.frame_count != 0
            || release_selection.word_count != 0 || release_selection.frame_count != 0) {
            micros_user_address_space_panic_invariant("user-address-space-scratch-release");
        }
        clear_scratch_bitmap(reachable_selection.bitmap, lease->word_count);
        clear_scratch_bitmap(release_selection.bitmap, lease->word_count);
    }
    lease->active = false;
    lease->mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE;
    lease->frame_count = 0;
    lease->word_count = 0;
    lease->reachable_bitmap = NULL;
    lease->release_bitmap = NULL;
    lease->reachable_selection = NULL;
    lease->release_selection = NULL;
    scratch_mode = MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
}

bool micros_user_address_space_process_handles_equal(struct micros_process_handle left,
                                                     struct micros_process_handle right) {
    return (left.slot == right.slot && left.generation == right.generation);
}

static uint64_t read_satp(void) {
    uint64_t satp;

    __asm__ volatile("csrr %0, satp" : "=r"(satp));
    return satp;
}

uint64_t micros_user_address_space_expected_satp(uint64_t root) {
    return MICROS_RISCV_SATP_MODE_SV39 | (root >> 12);
}

uint64_t micros_user_address_space_active_root(void) {
    const uint64_t ppn_mask = (UINT64_C(1) << 44) - UINT64_C(1);
    uint64_t satp = read_satp();

    if ((satp & MICROS_RISCV_SATP_MODE_SV39) == 0) {
        return 0;
    }
    return (satp & ppn_mask) << 12;
}

_Noreturn void micros_user_address_space_panic_invariant(const char *reason) {
    struct micros_hart *hart = micros_kernel_object_runtime_current_hart();
    uintptr_t hart_id = hart == NULL ? 0 : hart->hardware_id;

    MICROS_PANIC(hart_id, reason);
}

/* ---- Page table & managed-range primitives ---- */

_Static_assert(sizeof(struct micros_user_address_space_page_table) == MICROS_SV39_PAGE_SIZE,
               "user page tables must occupy one base page");

bool micros_user_address_space_bytes_equal(
    const void *left,
    const void *right,
    size_t size
)
{
    const uint8_t *a = left;
    const uint8_t *b = right;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if ((((uintptr_t)a | (uintptr_t)b) & 7U) == 0U) {
        while (size - i >= 8U) {
            uint64_t wa;
            uint64_t wb;

            __builtin_memcpy_inline(
                &wa, (const uint64_t *)__builtin_assume_aligned(a + i, 8U), 8U
            );
            __builtin_memcpy_inline(
                &wb, (const uint64_t *)__builtin_assume_aligned(b + i, 8U), 8U
            );
            if (wa != wb) {
                return false;
            }
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

void micros_user_address_space_clear_page(uint64_t physical_address)
{
    uint64_t *words = (uint64_t *)micros_phys_to_virt(physical_address);

    for (size_t index = 0U; index < MICROS_SV39_PAGE_SIZE / sizeof(uint64_t); ++index) {
        words[index] = 0U;
    }
}

bool micros_user_address_space_user_page_is_valid(uint64_t virtual_address)
{
    return (virtual_address >= MICROS_USER_VIRTUAL_BASE
            && virtual_address < MICROS_USER_VIRTUAL_END
            && (virtual_address & (MICROS_SV39_PAGE_SIZE - 1U)) == 0U
            && micros_sv39_virtual_address_is_canonical(virtual_address));
}

bool micros_user_address_space_user_byte_address_is_valid(uint64_t virtual_address)
{
    return (virtual_address >= MICROS_USER_VIRTUAL_BASE
            && virtual_address < MICROS_USER_VIRTUAL_END
            && micros_sv39_virtual_address_is_canonical(virtual_address));
}

bool micros_user_address_space_permissions_are_valid(uint32_t permissions)
{
    const uint32_t allowed =
        MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE | MICROS_SV39_PERMISSION_EXECUTE;

    return (permissions != 0U && (permissions & ~allowed) == 0U
            && ((permissions & MICROS_SV39_PERMISSION_WRITE) == 0U
                || (permissions & MICROS_SV39_PERMISSION_READ) != 0U)
            && ((permissions & (MICROS_SV39_PERMISSION_WRITE | MICROS_SV39_PERMISSION_EXECUTE))
                != (MICROS_SV39_PERMISSION_WRITE | MICROS_SV39_PERMISSION_EXECUTE)));
}

bool micros_user_address_space_frame_index(
    const struct micros_frame_ownership *ledger,
    uint64_t physical_address,
    uint64_t *frame_index
)
{
    size_t first = 0U;
    size_t end;

    if (ledger == NULL || frame_index == NULL
        || (physical_address & (MICROS_SV39_PAGE_SIZE - 1U)) != 0U) {
        return false;
    }
    end = ledger->managed_range_count;
    if (end == 1U) {
        const struct micros_frame_range_snapshot *range = &ledger->managed_ranges[0];

        if (physical_address >= range->base) {
            uint64_t offset = (physical_address - range->base) / MICROS_SV39_PAGE_SIZE;

            if (offset < range->frame_count) {
                *frame_index = range->bitmap_offset + offset;
                return *frame_index < ledger->managed_frame_count;
            }
        }
        return false;
    }
    while (first < end) {
        size_t middle = first + (end - first) / 2U;
        const struct micros_frame_range_snapshot *range = &ledger->managed_ranges[middle];

        if (physical_address < range->base) {
            end = middle;
        } else {
            uint64_t offset = (physical_address - range->base) / MICROS_SV39_PAGE_SIZE;

            if (offset >= range->frame_count) {
                first = middle + 1U;
            } else {
                *frame_index = range->bitmap_offset + offset;
                return *frame_index < ledger->managed_frame_count;
            }
        }
    }
    return false;
}

bool micros_user_address_space_physical_address(
    const struct micros_frame_ownership *ledger,
    uint64_t frame_index,
    uint64_t *physical_address
)
{
    size_t first = 0U;
    size_t end;

    if (ledger == NULL || physical_address == NULL || frame_index >= ledger->managed_frame_count) {
        return false;
    }
    end = ledger->managed_range_count;
    if (end == 1U) {
        const struct micros_frame_range_snapshot *range = &ledger->managed_ranges[0];

        if (frame_index >= range->bitmap_offset) {
            uint64_t offset = frame_index - range->bitmap_offset;

            if (offset < range->frame_count) {
                *physical_address = range->base + offset * MICROS_SV39_PAGE_SIZE;
                return true;
            }
        }
        return false;
    }
    while (first < end) {
        size_t middle = first + (end - first) / 2U;
        const struct micros_frame_range_snapshot *range = &ledger->managed_ranges[middle];

        if (frame_index < range->bitmap_offset) {
            end = middle;
        } else {
            uint64_t offset = frame_index - range->bitmap_offset;

            if (offset >= range->frame_count) {
                first = middle + 1U;
            } else {
                *physical_address = range->base + offset * MICROS_SV39_PAGE_SIZE;
                return true;
            }
        }
    }
    return false;
}

enum micros_user_address_space_error
micros_user_address_space_decode_pte(uint64_t pte, struct micros_sv39_decoded_pte *decoded)
{
    if (micros_sv39_decode_pte(pte, decoded) != MICROS_SV39_OK) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_PTE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

enum micros_user_address_space_error micros_user_address_space_read_page_indices(
    uint64_t virtual_address, struct micros_user_address_space_page_indices *indices
)
{
    if (indices == NULL
        || micros_sv39_vpn_index(virtual_address, 2, &indices->root) != MICROS_SV39_OK
        || indices->root >= MICROS_SV39_USER_ROOT_SLOT_COUNT
        || micros_sv39_vpn_index(virtual_address, 1, &indices->middle) != MICROS_SV39_OK
        || micros_sv39_vpn_index(virtual_address, 0, &indices->leaf) != MICROS_SV39_OK) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}

void micros_user_address_space_clear_bitmap(uint64_t *bitmap, size_t word_count)
{
    for (size_t index = 0U; index < word_count; ++index) {
        bitmap[index] = 0U;
    }
}

bool micros_user_address_space_bitmap_contains(
    const uint64_t *bitmap, size_t word_count, uint64_t frame_index
)
{
    size_t word_index = (size_t)(frame_index / 64U);

    return (bitmap != NULL && word_index < word_count
            && (bitmap[word_index] & (UINT64_C(1) << (frame_index % 64U))) != 0U);
}

bool micros_user_address_space_bitmap_add(
    uint64_t *bitmap, size_t word_count, uint64_t frame_index
)
{
    size_t word_index = (size_t)(frame_index / 64U);

    if (bitmap == NULL || word_index >= word_count) {
        return false;
    }
    bitmap[word_index] |= UINT64_C(1) << (frame_index % 64U);
    return true;
}

enum micros_user_address_space_error micros_user_address_space_require_idle(
    const struct micros_user_address_space_runtime_view *view)
{
    if (view == NULL || view->ledger == NULL) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_ARGUMENT;
    }
    if (scratch_mode != MICROS_USER_ADDRESS_SPACE_SCRATCH_IDLE) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_BUSY;
    }
    if (riscv_irq_is_enabled() || view->ledger->managed_frame_count == 0
        || view->ledger->managed_frame_count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES) {
        return MICROS_USER_ADDRESS_SPACE_ERROR_INVARIANT;
    }
    return MICROS_USER_ADDRESS_SPACE_OK;
}
