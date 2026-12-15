#ifndef MICROS_KERNEL_SMP_SMP_CORE_H
#define MICROS_KERNEL_SMP_SMP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"

struct micros_ticket_lock {
    uint32_t next_ticket;
    uint32_t serving_ticket;
};

void micros_ticket_lock_init(struct micros_ticket_lock *lock);
void micros_ticket_lock_acquire(struct micros_ticket_lock *lock);
bool micros_ticket_lock_try_acquire(struct micros_ticket_lock *lock);
void micros_ticket_lock_release(struct micros_ticket_lock *lock);
bool micros_ticket_lock_is_locked(const struct micros_ticket_lock *lock);

uint64_t micros_smp_other_harts_mask(
    uint64_t online_hart_id_mask,
    uintptr_t self_hart_id
);

uint64_t micros_smp_affinity_effective_mask(
    uint64_t affinity_mask,
    uint64_t online_slot_mask
);

bool micros_smp_affinity_allows_slot(
    uint64_t affinity_mask,
    uint64_t online_slot_mask,
    size_t slot
);

bool micros_smp_affinity_canonicalize(
    uint64_t requested_mask,
    uint64_t online_slot_mask,
    uint64_t *stored_out,
    uint64_t *effective_out
);

bool micros_smp_select_idle_hart_for_mask(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    uint64_t allowed_mask,
    size_t exclude_slot,
    size_t *target_slot_out
);

bool micros_smp_select_idle_hart(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t exclude_slot,
    size_t *target_slot_out
);

bool micros_smp_migrate_thread_to_hart(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread_handle,
    struct micros_hart_handle target_hart_handle
);

bool micros_smp_select_steal_candidate_filtered(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    const uint64_t *quiesce_bitmap,
    size_t *victim_slot_out,
    struct micros_thread_handle *thread_out
);

bool micros_smp_select_steal_candidate(
    const struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    size_t thief_slot,
    size_t *victim_slot_out,
    struct micros_thread_handle *thread_out
);

bool micros_smp_steal_runnable_thread_filtered(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    const uint64_t *quiesce_bitmap,
    struct micros_thread_handle *stolen_out
);

bool micros_smp_steal_from_victim_filtered(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    size_t victim_slot,
    const uint64_t *quiesce_bitmap,
    struct micros_thread_handle *stolen_out
);

bool micros_smp_steal_runnable_thread(
    struct micros_kernel_objects *objects,
    uint64_t online_slot_mask,
    struct micros_hart_handle thief_handle,
    struct micros_thread_handle *stolen_out
);

#endif
