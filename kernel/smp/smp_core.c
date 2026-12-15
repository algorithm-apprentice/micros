#include "kernel/smp/smp_core.h"

#include "kernel/scheduler/scheduler_core_private.h"

void micros_ticket_lock_init(struct micros_ticket_lock *lock)
{
    if (lock == NULL) {
        return;
    }
    __atomic_store_n(&lock->next_ticket, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&lock->serving_ticket, 0U, __ATOMIC_RELEASE);
}

void micros_ticket_lock_acquire(struct micros_ticket_lock *lock)
{
    uint32_t my_ticket;

    if (lock == NULL) {
        return;
    }
    my_ticket = __atomic_fetch_add(&lock->next_ticket, 1U, __ATOMIC_RELAXED);
    while (__atomic_load_n(&lock->serving_ticket, __ATOMIC_ACQUIRE) != my_ticket) {
#if defined(__riscv)
        __asm__ volatile("" ::: "memory");
#endif
    }
}

bool micros_ticket_lock_try_acquire(struct micros_ticket_lock *lock)
{
    uint32_t serving;
    uint32_t next;

    if (lock == NULL) {
        return false;
    }
    serving = __atomic_load_n(&lock->serving_ticket, __ATOMIC_ACQUIRE);
    next = serving;
    return __atomic_compare_exchange_n(
        &lock->next_ticket,
        &next,
        serving + 1U,
        false,
        __ATOMIC_ACQUIRE,
        __ATOMIC_RELAXED
    );
}

void micros_ticket_lock_release(struct micros_ticket_lock *lock)
{
    uint32_t next;

    if (lock == NULL) {
        return;
    }
    next = __atomic_load_n(&lock->serving_ticket, __ATOMIC_RELAXED) + 1U;
    __atomic_store_n(&lock->serving_ticket, next, __ATOMIC_RELEASE);
}

bool micros_ticket_lock_is_locked(const struct micros_ticket_lock *lock)
{
    uint32_t serving;
    uint32_t next;

    if (lock == NULL) {
        return false;
    }
    serving = __atomic_load_n(&lock->serving_ticket, __ATOMIC_ACQUIRE);
    next = __atomic_load_n(&lock->next_ticket, __ATOMIC_ACQUIRE);
    return serving != next;
}

uint64_t micros_smp_other_harts_mask(
    uint64_t online_hart_id_mask,
    uintptr_t self_hart_id
)
{
    if (self_hart_id >= 64U) {
        return online_hart_id_mask;
    }
    return online_hart_id_mask & ~(UINT64_C(1) << (unsigned int)self_hart_id);
}

uint64_t micros_smp_affinity_effective_mask(
    uint64_t affinity_mask,
    uint64_t online_slot_mask
)
{
    uint64_t eff;

    if (online_slot_mask == 0U) {
        return 0U;
    }
    eff = (affinity_mask == 0U) ? online_slot_mask : (affinity_mask & online_slot_mask);
    return eff != 0U ? eff : online_slot_mask;
}

bool micros_smp_affinity_allows_slot(
    uint64_t affinity_mask,
    uint64_t online_slot_mask,
    size_t slot
)
{
    uint64_t eff;

    if (slot >= MICROS_HART_CAPACITY) {
        return false;
    }
    eff = micros_smp_affinity_effective_mask(affinity_mask, online_slot_mask);
    return (eff & (UINT64_C(1) << slot)) != 0U;
}

bool micros_smp_affinity_canonicalize(
    uint64_t requested_mask,
    uint64_t online_slot_mask,
    uint64_t *stored_out,
    uint64_t *effective_out
)
{
    uint64_t eff = requested_mask & online_slot_mask;

    if (eff == 0U) {
        return false;
    }
    if (stored_out != NULL) {
        *stored_out = (eff == online_slot_mask) ? 0U : eff;
    }
    if (effective_out != NULL) {
        *effective_out = eff;
    }
    return true;
}

bool micros_smp_select_idle_hart_for_mask(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    uint64_t allowed_mask,
    size_t exclude_slot,
    size_t *target_slot_out
)
{
    uint64_t eff_mask;

    if (objects == NULL || target_slot_out == NULL) {
        return false;
    }
    eff_mask = micros_smp_affinity_effective_mask(allowed_mask, online_slot_mask);
    for (size_t slot = 0; slot < MICROS_HART_CAPACITY; ++slot) {
        const struct micros_hart *hart = &objects->harts[slot];

        if (slot == exclude_slot) {
            continue;
        }
        if ((eff_mask & (UINT64_C(1) << slot)) == 0U) {
            continue;
        }
        if (
            hart->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && hart->trap_installed
            && hart->current_thread.generation == 0U
            && __atomic_load_n(&hart->ready_count, __ATOMIC_RELAXED) == 0U
        ) {
            *target_slot_out = slot;
            return true;
        }
    }
    return false;
}

bool micros_smp_select_idle_hart(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t exclude_slot,
    size_t *target_slot_out
)
{
    return micros_smp_select_idle_hart_for_mask(
        objects, online_slot_mask, 0U, exclude_slot, target_slot_out
    );
}

static bool smp_bitmap_test(const uint64_t *bitmap, size_t slot)
{
    if (bitmap == NULL || slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    return (bitmap[slot / 64U] & (UINT64_C(1) << (slot % 64U))) != 0U;
}

static bool select_steal_candidate_from_victim(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    size_t slot,
    const uint64_t *quiesce_bitmap,
    uint8_t *prio_out,
    struct micros_thread_handle *thread_out
)
{
    const struct micros_hart *victim;

    if (
        objects == NULL
        || slot >= MICROS_HART_CAPACITY
        || slot == thief_slot
        || (online_slot_mask & (UINT64_C(1) << slot)) == 0U
    ) {
        return false;
    }
    victim = &objects->harts[slot];
    if (victim->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE || victim->ready_count == 0U) {
        return false;
    }
    /* Do not steal the sole queued thread from a hart that is not running another thread. */
    if (victim->current_thread.generation == 0U && victim->ready_count < 2U) {
        return false;
    }
    for (uint8_t prio = 0; prio < MICROS_SCHEDULER_PRIORITY_COUNT; ++prio) {
        struct micros_thread_handle cursor = victim->ready_head[prio];
        size_t steps = 0U;

        while (cursor.generation != 0U && steps < MICROS_THREAD_CAPACITY) {
            const struct micros_thread *thread;

            ++steps;
            if (cursor.slot >= MICROS_THREAD_CAPACITY) {
                break;
            }
            thread = &objects->threads[cursor.slot];
            if (
                !smp_bitmap_test(quiesce_bitmap, cursor.slot)
                && !scheduler_core_thread_handles_equal(cursor, victim->current_thread)
                && !scheduler_core_thread_handles_equal(cursor, victim->accounted_thread)
                && thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
                && thread->generation == cursor.generation
                && thread->scheduler_assigned
                && thread->context_attached
                && thread->runtime_flags == 0U
                && thread->ready_linked
                && micros_smp_affinity_allows_slot(
                    thread->cpu_affinity_mask, online_slot_mask, thief_slot
                )
            ) {
                if (prio_out != NULL) {
                    *prio_out = prio;
                }
                *thread_out = cursor;
                return true;
            }
            cursor = thread->ready_next;
        }
    }
    return false;
}

bool micros_smp_select_steal_candidate_filtered(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    const uint64_t *quiesce_bitmap,
    size_t *victim_slot_out,
    struct micros_thread_handle *thread_out
)
{
    bool found = false;
    uint8_t best_prio = MICROS_SCHEDULER_PRIORITY_COUNT;
    uint32_t best_load = 0U;
    size_t best_victim = 0U;
    struct micros_thread_handle best_thread = {0, 0};

    if (objects == NULL || victim_slot_out == NULL || thread_out == NULL) {
        return false;
    }
    for (size_t slot = 0; slot < MICROS_HART_CAPACITY; ++slot) {
        uint8_t prio = MICROS_SCHEDULER_PRIORITY_COUNT;
        struct micros_thread_handle candidate = {0, 0};

        if (!select_steal_candidate_from_victim(
                objects, online_slot_mask, thief_slot, slot, quiesce_bitmap, &prio, &candidate
            )) {
            continue;
        }
        if (
            !found
            || prio < best_prio
            || (prio == best_prio && objects->harts[slot].ready_count > best_load)
        ) {
            found = true;
            best_prio = prio;
            best_load = objects->harts[slot].ready_count;
            best_victim = slot;
            best_thread = candidate;
        }
    }
    if (!found) {
        return false;
    }
    *victim_slot_out = best_victim;
    *thread_out = best_thread;
    return true;
}

bool micros_smp_select_steal_candidate(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    size_t *victim_slot_out,
    struct micros_thread_handle *thread_out
)
{
    return micros_smp_select_steal_candidate_filtered(
        objects, online_slot_mask, thief_slot, NULL, victim_slot_out, thread_out
    );
}

static bool steal_selected_candidate(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle thief_handle,
    size_t victim_slot,
    struct micros_thread_handle candidate,
    struct micros_thread_handle *stolen_out
)
{
    struct micros_hart *victim = &objects->harts[victim_slot];
    struct micros_hart *thief = &objects->harts[thief_handle.slot];
    struct micros_thread *thread = &objects->threads[candidate.slot];

    if (
        scheduler_core_preflight_tail_enqueue(
            objects,
            thief,
            candidate,
            thread->scheduler_priority
        ) != MICROS_KERNEL_OBJECT_OK
    ) {
        return false;
    }
    if (scheduler_core_queue_dequeue(objects, victim, candidate) != MICROS_KERNEL_OBJECT_OK) {
        return false;
    }
    thread->scheduler_hart = thief_handle;
    scheduler_core_queue_enqueue_tail_prevalidated(objects, thief, candidate);
    if (stolen_out != NULL) {
        *stolen_out = candidate;
    }
    return true;
}

bool micros_smp_steal_from_victim_filtered(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    size_t victim_slot,
    const uint64_t *quiesce_bitmap,
    struct micros_thread_handle *stolen_out
)
{
    struct micros_thread_handle candidate = {0, 0};
    struct micros_hart *thief;

    if (
        objects == NULL
        || thief_handle.slot >= MICROS_HART_CAPACITY
        || thief_handle.generation == 0U
        || victim_slot >= MICROS_HART_CAPACITY
        || victim_slot == thief_handle.slot
    ) {
        return false;
    }
    thief = &objects->harts[thief_handle.slot];
    if (
        thief->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thief->generation != thief_handle.generation
    ) {
        return false;
    }
    if (!select_steal_candidate_from_victim(
            objects,
            online_slot_mask,
            thief_handle.slot,
            victim_slot,
            quiesce_bitmap,
            NULL,
            &candidate
        )) {
        return false;
    }
    return steal_selected_candidate(objects, thief_handle, victim_slot, candidate, stolen_out);
}

bool micros_smp_steal_runnable_thread_filtered(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    const uint64_t *quiesce_bitmap,
    struct micros_thread_handle *stolen_out
)
{
    size_t victim_slot = 0U;
    struct micros_thread_handle candidate = {0, 0};
    struct micros_hart *thief;

    if (
        objects == NULL
        || thief_handle.slot >= MICROS_HART_CAPACITY
        || thief_handle.generation == 0U
    ) {
        return false;
    }
    thief = &objects->harts[thief_handle.slot];
    if (
        thief->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thief->generation != thief_handle.generation
    ) {
        return false;
    }
    if (!micros_smp_select_steal_candidate_filtered(
            objects,
            online_slot_mask,
            thief_handle.slot,
            quiesce_bitmap,
            &victim_slot,
            &candidate
        )) {
        return false;
    }
    return steal_selected_candidate(objects, thief_handle, victim_slot, candidate, stolen_out);
}

bool micros_smp_migrate_thread_to_hart(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    struct micros_hart_handle target_hart_handle
)
{
    struct micros_thread *thread;
    struct micros_hart *old_hart;
    struct micros_hart *target_hart;
    bool was_linked;

    if (
        objects == NULL
        || thread_handle.generation == 0U
        || thread_handle.slot >= MICROS_THREAD_CAPACITY
        || target_hart_handle.generation == 0U
        || target_hart_handle.slot >= MICROS_HART_CAPACITY
    ) {
        return false;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != thread_handle.generation
        || !thread->scheduler_assigned
        || thread->scheduler_hart.slot >= MICROS_HART_CAPACITY
        || thread->scheduler_hart.generation == 0U
    ) {
        return false;
    }
    if (
        thread->scheduler_hart.slot == target_hart_handle.slot
        && thread->scheduler_hart.generation == target_hart_handle.generation
    ) {
        return true;
    }
    old_hart = &objects->harts[thread->scheduler_hart.slot];
    target_hart = &objects->harts[target_hart_handle.slot];
    if (
        old_hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || old_hart->generation != thread->scheduler_hart.generation
        || target_hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target_hart->generation != target_hart_handle.generation
    ) {
        return false;
    }
    if (
        scheduler_core_thread_handles_equal(old_hart->current_thread, thread_handle)
        || scheduler_core_thread_handles_equal(old_hart->accounted_thread, thread_handle)
    ) {
        return false;
    }
    was_linked = thread->ready_linked;
    if (was_linked) {
        if (
            scheduler_core_preflight_tail_enqueue(
                objects,
                target_hart,
                thread_handle,
                thread->scheduler_priority
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            return false;
        }
        if (scheduler_core_queue_dequeue(objects, old_hart, thread_handle)
            != MICROS_KERNEL_OBJECT_OK) {
            return false;
        }
    }
    thread->scheduler_hart = target_hart_handle;
    if (was_linked) {
        scheduler_core_queue_enqueue_tail_prevalidated(objects, target_hart, thread_handle);
    }
    return true;
}

bool micros_smp_steal_runnable_thread(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    struct micros_thread_handle *stolen_out
)
{
    return micros_smp_steal_runnable_thread_filtered(
        objects, online_slot_mask, thief_handle, NULL, stolen_out
    );
}
