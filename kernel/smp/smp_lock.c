#include "kernel/smp/smp_lock.h"

static struct micros_smp_lock_table g_smp_lock_table;

static const uint8_t k_domain_rank[MICROS_LOCK_DOMAIN_COUNT] = {
    [MICROS_LOCK_DOMAIN_KERNEL] = (uint8_t)MICROS_LOCK_RANK_KERNEL,
    [MICROS_LOCK_DOMAIN_MM] = (uint8_t)MICROS_LOCK_RANK_MM,
    [MICROS_LOCK_DOMAIN_GRANT] = (uint8_t)MICROS_LOCK_RANK_GRANT,
    [MICROS_LOCK_DOMAIN_FUTEX] = (uint8_t)MICROS_LOCK_RANK_FUTEX,
    [MICROS_LOCK_DOMAIN_IPC] = (uint8_t)MICROS_LOCK_RANK_IPC,
    [MICROS_LOCK_DOMAIN_PERF] = (uint8_t)MICROS_LOCK_RANK_PERF,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 0U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 1U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 2U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 3U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 4U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 5U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 6U] = (uint8_t)MICROS_LOCK_RANK_RQ,
    [MICROS_LOCK_DOMAIN_RQ_BASE + 7U] = (uint8_t)MICROS_LOCK_RANK_RQ,
};

uint32_t micros_smp_lock_domain_rank(uint32_t domain)
{
    if (domain >= MICROS_LOCK_DOMAIN_COUNT) {
        return (uint32_t)MICROS_LOCK_RANK_COUNT;
    }
    return (uint32_t)k_domain_rank[domain];
}

void micros_smp_lock_table_init(struct micros_smp_lock_table *table)
{
    if (table == NULL) {
        return;
    }
    for (uint32_t d = 0U; d < MICROS_LOCK_DOMAIN_COUNT; ++d) {
        micros_ticket_lock_init(&table->slots[d].ticket);
        table->slots[d].owner_hart = -1;
        table->slots[d].rank = micros_smp_lock_domain_rank(d);
        __atomic_store_n(&table->slots[d].acquisitions, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&table->slots[d].contentions, 0U, __ATOMIC_RELAXED);
        __atomic_store_n(&table->slots[d].max_spins, 0U, __ATOMIC_RELAXED);
    }
    for (size_t h = 0U; h < MICROS_HART_CAPACITY; ++h) {
        table->harts[h].held_mask = 0U;
    }
    __atomic_store_n(&table->bkl_bypass_syscalls, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->bkl_bypass_timers, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->bkl_bypass_futex_wakes, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->bkl_bypass_grants, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->bkl_bypass_ipc, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->affinity_migrations, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->steal_successes, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->order_violations, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&table->initialized, true, __ATOMIC_RELEASE);
}

bool micros_smp_lock_order_allows(
    const struct micros_smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
)
{
    uint32_t held;
    uint32_t new_rank;
    uint32_t mask;

    if (
        table == NULL
        || hart_slot >= MICROS_HART_CAPACITY
        || domain >= MICROS_LOCK_DOMAIN_COUNT
    ) {
        return false;
    }
    held = table->harts[hart_slot].held_mask;
    if (held == 0U) {
        return true;
    }
    if ((held & (UINT32_C(1) << domain)) != 0U) {
        return false;
    }
    new_rank = (uint32_t)k_domain_rank[domain];
    mask = held;
    while (mask != 0U) {
        uint32_t d = (uint32_t)__builtin_ctz(mask);
        uint32_t held_rank = (uint32_t)k_domain_rank[d];

        mask &= mask - 1U;
        if (held_rank > new_rank) {
            return false;
        }
        if (held_rank == new_rank) {
            /* Same-rank nesting is legal ONLY for distinct per-hart RQ locks in ascending order. */
            if (new_rank != (uint32_t)MICROS_LOCK_RANK_RQ || d >= domain) {
                return false;
            }
        }
    }
    return true;
}

bool micros_smp_lock_acquire(
    struct micros_smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
)
{
    struct micros_smp_lock_slot *slot;
    uint32_t my_ticket;
    uint64_t spins = 0U;

    if (
        table == NULL
        || !__atomic_load_n(&table->initialized, __ATOMIC_ACQUIRE)
        || hart_slot >= MICROS_HART_CAPACITY
        || domain >= MICROS_LOCK_DOMAIN_COUNT
    ) {
        return false;
    }
    if (!micros_smp_lock_order_allows(table, hart_slot, domain)) {
        (void)__atomic_fetch_add(&table->order_violations, 1U, __ATOMIC_RELAXED);
        return false;
    }
    slot = &table->slots[domain];
    my_ticket = __atomic_fetch_add(&slot->ticket.next_ticket, 1U, __ATOMIC_RELAXED);
    while (__atomic_load_n(&slot->ticket.serving_ticket, __ATOMIC_ACQUIRE) != my_ticket) {
        ++spins;
#if defined(__riscv)
        __asm__ volatile("" ::: "memory");
#endif
    }
    if (slot->owner_hart != -1) {
        (void)__atomic_fetch_add(&table->order_violations, 1U, __ATOMIC_RELAXED);
        micros_ticket_lock_release(&slot->ticket);
        return false;
    }
    slot->owner_hart = (int32_t)hart_slot;
    table->harts[hart_slot].held_mask |= UINT32_C(1) << domain;
    __atomic_store_n(&slot->acquisitions, slot->acquisitions + 1U, __ATOMIC_RELAXED);
    if (spins != 0U) {
        __atomic_store_n(&slot->contentions, slot->contentions + 1U, __ATOMIC_RELAXED);
        if (spins > slot->max_spins) {
            __atomic_store_n(&slot->max_spins, spins, __ATOMIC_RELAXED);
        }
    }
    return true;
}

bool micros_smp_lock_release(
    struct micros_smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
)
{
    struct micros_smp_lock_slot *slot;
    uint32_t bit;

    if (
        table == NULL
        || !__atomic_load_n(&table->initialized, __ATOMIC_ACQUIRE)
        || hart_slot >= MICROS_HART_CAPACITY
        || domain >= MICROS_LOCK_DOMAIN_COUNT
    ) {
        return false;
    }
    bit = UINT32_C(1) << domain;
    if ((table->harts[hart_slot].held_mask & bit) == 0U) {
        return false;
    }
    slot = &table->slots[domain];
    table->harts[hart_slot].held_mask &= ~bit;
    if (slot->owner_hart != (int32_t)hart_slot) {
        (void)__atomic_fetch_add(&table->order_violations, 1U, __ATOMIC_RELAXED);
        return false;
    }
    slot->owner_hart = -1;
    micros_ticket_lock_release(&slot->ticket);
    return true;
}

struct micros_ticket_lock *micros_smp_lock_prepare_exit(
    struct micros_smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
)
{
    struct micros_smp_lock_slot *slot;
    uint32_t bit;

    if (
        table == NULL
        || !__atomic_load_n(&table->initialized, __ATOMIC_ACQUIRE)
        || hart_slot >= MICROS_HART_CAPACITY
        || domain >= MICROS_LOCK_DOMAIN_COUNT
    ) {
        return NULL;
    }
    bit = UINT32_C(1) << domain;
    if ((table->harts[hart_slot].held_mask & bit) == 0U) {
        return NULL;
    }
    slot = &table->slots[domain];
    table->harts[hart_slot].held_mask &= ~bit;
    if (slot->owner_hart != (int32_t)hart_slot) {
        (void)__atomic_fetch_add(&table->order_violations, 1U, __ATOMIC_RELAXED);
        return NULL;
    }
    slot->owner_hart = -1;
    return &slot->ticket;
}

bool micros_smp_lock_is_held(
    const struct micros_smp_lock_table *table,
    size_t hart_slot,
    uint32_t domain
)
{
    if (
        table == NULL
        || !__atomic_load_n(&table->initialized, __ATOMIC_ACQUIRE)
        || hart_slot >= MICROS_HART_CAPACITY
        || domain >= MICROS_LOCK_DOMAIN_COUNT
    ) {
        return false;
    }
    return (table->harts[hart_slot].held_mask & (UINT32_C(1) << domain)) != 0U;
}

bool micros_smp_rq_lock_pair(
    struct micros_smp_lock_table *table,
    size_t hart_slot,
    size_t rq_a,
    size_t rq_b
)
{
    size_t lo;
    size_t hi;

    if (rq_a >= MICROS_LOCK_DOMAIN_RQ_COUNT || rq_b >= MICROS_LOCK_DOMAIN_RQ_COUNT) {
        return false;
    }
    if (rq_a == rq_b) {
        return micros_smp_lock_acquire(
            table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)rq_a
        );
    }
    lo = rq_a < rq_b ? rq_a : rq_b;
    hi = rq_a < rq_b ? rq_b : rq_a;
    if (!micros_smp_lock_acquire(table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)lo)) {
        return false;
    }
    if (!micros_smp_lock_acquire(table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)hi)) {
        (void)micros_smp_lock_release(table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)lo);
        return false;
    }
    return true;
}

bool micros_smp_rq_unlock_pair(
    struct micros_smp_lock_table *table,
    size_t hart_slot,
    size_t rq_a,
    size_t rq_b
)
{
    size_t lo;
    size_t hi;
    bool ok_hi;
    bool ok_lo;

    if (rq_a >= MICROS_LOCK_DOMAIN_RQ_COUNT || rq_b >= MICROS_LOCK_DOMAIN_RQ_COUNT) {
        return false;
    }
    if (rq_a == rq_b) {
        return micros_smp_lock_release(
            table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)rq_a
        );
    }
    lo = rq_a < rq_b ? rq_a : rq_b;
    hi = rq_a < rq_b ? rq_b : rq_a;
    ok_hi = micros_smp_lock_release(table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)hi);
    ok_lo = micros_smp_lock_release(table, hart_slot, MICROS_LOCK_DOMAIN_RQ_BASE + (uint32_t)lo);
    return ok_hi && ok_lo;
}

void micros_smp_lock_note_bkl_bypass_syscall(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->bkl_bypass_syscalls, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_bkl_bypass_timer(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->bkl_bypass_timers, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_bkl_bypass_futex_wake(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->bkl_bypass_futex_wakes, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_bkl_bypass_grant(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->bkl_bypass_grants, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_bkl_bypass_ipc(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->bkl_bypass_ipc, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_affinity_migration(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->affinity_migrations, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lock_note_steal_success(struct micros_smp_lock_table *table)
{
    if (table != NULL) {
        (void)__atomic_fetch_add(&table->steal_successes, 1U, __ATOMIC_RELAXED);
    }
}

void micros_smp_lockstat_capture(
    const struct micros_smp_lock_table *table,
    uint32_t online_harts,
    struct micros_lockstat_snapshot *out
)
{
    if (out == NULL) {
        return;
    }
    out->version = MICROS_LOCKSTAT_VERSION;
    out->size = (uint32_t)sizeof(*out);
    out->online_harts = online_harts;
    out->reserved0 = 0U;
    if (table == NULL || !__atomic_load_n(&table->initialized, __ATOMIC_ACQUIRE)) {
        out->bkl_bypass_syscalls = 0U;
        out->bkl_bypass_timers = 0U;
        out->bkl_bypass_futex_wakes = 0U;
        out->bkl_bypass_grants = 0U;
        out->bkl_bypass_ipc = 0U;
        out->affinity_migrations = 0U;
        out->steal_successes = 0U;
        out->order_violations = 0U;
        for (uint32_t d = 0U; d < MICROS_LOCK_DOMAIN_COUNT; ++d) {
            out->locks[d].acquisitions = 0U;
            out->locks[d].contentions = 0U;
            out->locks[d].max_spins = 0U;
            out->locks[d].rank = micros_smp_lock_domain_rank(d);
            out->locks[d].reserved = 0U;
        }
        return;
    }
    out->bkl_bypass_syscalls = __atomic_load_n(&table->bkl_bypass_syscalls, __ATOMIC_RELAXED);
    out->bkl_bypass_timers = __atomic_load_n(&table->bkl_bypass_timers, __ATOMIC_RELAXED);
    out->bkl_bypass_futex_wakes = __atomic_load_n(&table->bkl_bypass_futex_wakes, __ATOMIC_RELAXED);
    out->bkl_bypass_grants = __atomic_load_n(&table->bkl_bypass_grants, __ATOMIC_RELAXED);
    out->bkl_bypass_ipc = __atomic_load_n(&table->bkl_bypass_ipc, __ATOMIC_RELAXED);
    out->affinity_migrations = __atomic_load_n(&table->affinity_migrations, __ATOMIC_RELAXED);
    out->steal_successes = __atomic_load_n(&table->steal_successes, __ATOMIC_RELAXED);
    out->order_violations = __atomic_load_n(&table->order_violations, __ATOMIC_RELAXED);
    for (uint32_t d = 0U; d < MICROS_LOCK_DOMAIN_COUNT; ++d) {
        out->locks[d].acquisitions = __atomic_load_n(&table->slots[d].acquisitions, __ATOMIC_RELAXED);
        out->locks[d].contentions = __atomic_load_n(&table->slots[d].contentions, __ATOMIC_RELAXED);
        out->locks[d].max_spins = __atomic_load_n(&table->slots[d].max_spins, __ATOMIC_RELAXED);
        out->locks[d].rank = table->slots[d].rank;
        out->locks[d].reserved = 0U;
    }
}

struct micros_smp_lock_table *micros_smp_lock_table_global(void)
{
    return &g_smp_lock_table;
}
