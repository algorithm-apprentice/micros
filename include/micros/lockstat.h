#ifndef MICROS_LOCKSTAT_H
#define MICROS_LOCKSTAT_H

#include <stdint.h>

enum {
    MICROS_LOCKSTAT_VERSION = 3U,
    LOCK_DOMAIN_KERNEL = 0U,
    LOCK_DOMAIN_OBJECTS = 1U,
    LOCK_DOMAIN_MM = 2U,
    LOCK_DOMAIN_GRANT = 3U,
    LOCK_DOMAIN_IRQ = 4U,
    LOCK_DOMAIN_FUTEX = 5U,
    LOCK_DOMAIN_IPC = 6U,
    LOCK_DOMAIN_PERF = 7U,
    LOCK_DOMAIN_RQ_BASE = 8U,
    LOCK_DOMAIN_RQ_COUNT = 8U,
    LOCK_DOMAIN_COUNT = 16U,
};

enum lock_rank {
    LOCK_RANK_KERNEL = 0,
    LOCK_RANK_OBJECTS = 1,
    LOCK_RANK_MM = 2,
    LOCK_RANK_GRANT = 3,
    LOCK_RANK_IRQ = 3,
    LOCK_RANK_FUTEX = 4,
    LOCK_RANK_IPC = 4,
    LOCK_RANK_RQ = 5,
    LOCK_RANK_PERF = 6,
    LOCK_RANK_COUNT = 7,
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
    struct micros_lockstat_entry locks[LOCK_DOMAIN_COUNT];
};

_Static_assert(
    sizeof(struct micros_lockstat_entry) == 32U,
    "micros_lockstat_entry ABI must remain 32 bytes"
);

_Static_assert(
    sizeof(struct micros_lockstat_snapshot) == 592U,
    "micros_lockstat_snapshot ABI must remain 592 bytes"
);

#endif
