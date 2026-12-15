#ifndef MICROS_LOCKSTAT_H
#define MICROS_LOCKSTAT_H

#include <stdint.h>

enum {
    MICROS_LOCKSTAT_VERSION = 2U,
    MICROS_LOCK_DOMAIN_KERNEL = 0U,
    MICROS_LOCK_DOMAIN_MM = 1U,
    MICROS_LOCK_DOMAIN_GRANT = 2U,
    MICROS_LOCK_DOMAIN_FUTEX = 3U,
    MICROS_LOCK_DOMAIN_IPC = 4U,
    MICROS_LOCK_DOMAIN_PERF = 5U,
    MICROS_LOCK_DOMAIN_RQ_BASE = 6U,
    MICROS_LOCK_DOMAIN_RQ_COUNT = 8U,
    MICROS_LOCK_DOMAIN_COUNT = 14U,
};

enum micros_lock_rank {
    MICROS_LOCK_RANK_KERNEL = 0,
    MICROS_LOCK_RANK_MM = 1,
    MICROS_LOCK_RANK_GRANT = 2,
    MICROS_LOCK_RANK_FUTEX = 3,
    MICROS_LOCK_RANK_IPC = 3,
    MICROS_LOCK_RANK_RQ = 4,
    MICROS_LOCK_RANK_PERF = 5,
    MICROS_LOCK_RANK_COUNT = 6,
};

struct micros_lockstat_entry {
    uint64_t acquisitions;
    uint64_t contentions;
    uint64_t max_spins;
    uint32_t rank;
    uint32_t reserved;
};

struct micros_lockstat_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t online_harts;
    uint32_t reserved0;
    uint64_t bkl_bypass_syscalls;
    uint64_t bkl_bypass_timers;
    uint64_t bkl_bypass_futex_wakes;
    uint64_t bkl_bypass_grants;
    uint64_t bkl_bypass_ipc;
    uint64_t affinity_migrations;
    uint64_t steal_successes;
    uint64_t order_violations;
    struct micros_lockstat_entry locks[MICROS_LOCK_DOMAIN_COUNT];
};

_Static_assert(
    sizeof(struct micros_lockstat_entry) == 32U,
    "micros_lockstat_entry ABI must remain 32 bytes"
);

_Static_assert(
    sizeof(struct micros_lockstat_snapshot) == 528U,
    "micros_lockstat_snapshot ABI must remain 528 bytes"
);

#endif
