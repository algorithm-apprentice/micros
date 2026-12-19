#ifndef KERNEL_SMP_SMP_LOCK_H
#define KERNEL_SMP_SMP_LOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/smp/smp_core.h"
#include "micros/lockstat.h"

struct smp_lock_slot {
    _Alignas(64) struct micros_ticket_lock ticket;
    int32_t owner_hart;
    uint32_t rank;
    uint64_t acquisitions;
    uint64_t contentions;
    uint64_t max_spins;
};

struct smp_hart_lock_state {
    _Alignas(64) uint32_t held_mask;
};

struct smp_lock_table {
    bool initialized;
    struct smp_lock_slot slots[LOCK_DOMAIN_COUNT];
    struct smp_hart_lock_state harts[HART_CAPACITY];
    _Alignas(64) uint64_t bkl_bypass_syscalls;
    uint64_t bkl_bypass_timers;
    uint64_t bkl_bypass_futex_wakes;
    uint64_t bkl_bypass_grants;
    uint64_t bkl_bypass_ipc;
    uint64_t affinity_migrations;
    uint64_t steal_successes;
    uint64_t order_violations;
};

void smp_lock_table_init(struct smp_lock_table *table);

uint32_t smp_lock_domain_rank(uint32_t domain);

bool smp_lock_order_allows(
    const struct smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
);

bool smp_lock_acquire(
    struct smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
);

bool smp_lock_release(
    struct smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
);

struct micros_ticket_lock *smp_lock_prepare_exit(
    struct smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
);

bool smp_lock_is_held(
    const struct smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
);

bool smp_rq_lock_pair(
    struct smp_lock_table *table,
    size_t hart_slot,
    size_t rq_a,
    size_t rq_b
);

bool smp_rq_unlock_pair(
    struct smp_lock_table *table,
    size_t hart_slot,
    size_t rq_a,
    size_t rq_b
);

void smp_lock_note_bkl_bypass_syscall(struct smp_lock_table *table);
void smp_lock_note_bkl_bypass_timer(struct smp_lock_table *table);
void smp_lock_note_bkl_bypass_futex_wake(struct smp_lock_table *table);
void smp_lock_note_bkl_bypass_grant(struct smp_lock_table *table);
void smp_lock_note_bkl_bypass_ipc(struct smp_lock_table *table);
void smp_lock_note_affinity_migration(struct smp_lock_table *table);
void smp_lock_note_steal_success(struct smp_lock_table *table);

void smp_lockstat_capture(
    const struct smp_lock_table *table,
    uint32_t online_harts,
    struct micros_lockstat_snapshot *out
);

struct smp_lock_table *smp_lock_table_global(void);

#endif
