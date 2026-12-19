#ifndef KERNEL_SMP_SMP_CORE_H
#define KERNEL_SMP_SMP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"

struct ticket_lock {
    uint32_t next_ticket;
    uint32_t serving_ticket;
};

void ticket_lock_init(struct ticket_lock *lock);
void ticket_lock_acquire(struct ticket_lock *lock);
bool ticket_lock_try_acquire(struct ticket_lock *lock);
void ticket_lock_release(struct ticket_lock *lock);
bool ticket_lock_is_locked(const struct ticket_lock *lock);

uint64_t smp_other_harts_mask(
    uint64_t online_hart_id_mask,
    uintptr_t self_hart_id
);

uint64_t smp_affinity_effective_mask(
    uint64_t affinity_mask,
    uint64_t online_slot_mask
);

bool smp_affinity_allows_slot(
    uint64_t affinity_mask,
    uint64_t online_slot_mask,
    size_t slot
);

bool smp_affinity_canonicalize(
    uint64_t requested_mask,
    uint64_t online_slot_mask,
    uint64_t *stored_out,
    uint64_t *effective_out
);

bool smp_select_idle_hart_for_mask(
    const struct kernel_objects *objects,
    uint64_t online_slot_mask,
    uint64_t allowed_mask,
    size_t exclude_slot,
    size_t *target_slot_out
);

bool smp_select_idle_hart(
    const struct kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t exclude_slot,
    size_t *target_slot_out
);

bool smp_migrate_thread_to_hart(
    struct kernel_objects *objects,
    struct thread_handle thread_handle,
    struct hart_handle target_hart_handle
);

bool smp_select_steal_candidate_filtered(
    const struct kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    const uint64_t *quiesce_bitmap,
    size_t *victim_slot_out,
    struct thread_handle *thread_out
);

bool smp_select_steal_candidate(
    const struct kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    size_t *victim_slot_out,
    struct thread_handle *thread_out
);

bool smp_steal_runnable_thread_filtered(
    struct kernel_objects *objects,
    uint64_t online_slot_mask,
    struct hart_handle thief_handle,
    const uint64_t *quiesce_bitmap,
    struct thread_handle *stolen_out
);

bool smp_steal_from_victim_filtered(
    struct kernel_objects *objects,
    uint64_t online_slot_mask,
    struct hart_handle thief_handle,
    size_t victim_slot,
    const uint64_t *quiesce_bitmap,
    struct thread_handle *stolen_out
);

bool smp_steal_runnable_thread(
    struct kernel_objects *objects,
    uint64_t online_slot_mask,
    struct hart_handle thief_handle,
    struct thread_handle *stolen_out
);

#endif
