#ifndef PERF_H
#define PERF_H

#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

enum {
    PERF_VERSION = 1,
    PERF_SYSCALL_SLOTS = 32,
    PERF_SAMPLE_RING_CAPACITY = 512,
    PERF_DRAIN_MAX = 32,
    PERF_PERIOD_MIN = 1,
    PERF_PERIOD_MAX = 1000,
    PERF_HART_INFO_SIZE = 96,
    PERF_SNAPSHOT_SIZE = 1120,
    PERF_SAMPLE_SIZE = 40,
    PERF_SAMPLE_BATCH_SIZE = 1312,
    PERF_CONTROL_REQ_SIZE = 32,
    VM_STATS_VERSION = 1,
    VM_STATS_SNAPSHOT_SIZE = 264,
};

#define PERF_SAMPLE_USER UINT32_C(0x00000001)
#define PERF_SAMPLE_KERNEL UINT32_C(0x00000002)
#define PERF_SAMPLE_IDLE UINT32_C(0x00000004)
#define PERF_SAMPLE_ALL_MASK \
    (PERF_SAMPLE_USER | PERF_SAMPLE_KERNEL | PERF_SAMPLE_IDLE)

enum perf_control_op {
    PERF_CTL_START = 1,
    PERF_CTL_STOP = 2,
    PERF_CTL_RESET = 3,
    PERF_CTL_INJECT_FAULT = 4,
};

struct perf_hart_info {
    uint32_t hart_id;
    uint32_t online;
    uint64_t user_ticks;
    uint64_t kernel_ticks;
    uint64_t idle_ticks;
    uint64_t timer_irqs;
    uint64_t ext_irqs;
    uint64_t soft_irqs;
    uint64_t syscalls;
    uint64_t context_switches;
    uint64_t page_faults;
    uint64_t tlb_shootdowns;
    uint64_t reserved0;
};

_Static_assert(
    sizeof(struct perf_hart_info) == PERF_HART_INFO_SIZE,
    "perf_hart_info ABI size changed"
);
_Static_assert(
    _Alignof(struct perf_hart_info) == 8,
    "perf_hart_info alignment changed"
);

struct perf_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t hart_count;
    uint32_t sampler_enabled;
    uint32_t sampler_period_ticks;
    uint32_t sampler_flags;
    uint32_t sampler_target_endpoint;
    uint32_t buffered_samples;
    uint64_t uptime_ns;
    uint64_t total_samples;
    uint64_t dropped_samples;
    uint64_t reserved0;
    uint32_t live_processes;
    uint32_t runnable_threads;
    uint32_t blocked_threads;
    uint32_t live_threads;
    uint64_t reserved1[2];
    uint64_t syscall_counts[PERF_SYSCALL_SLOTS];
    struct perf_hart_info harts[HART_CAPACITY];
};

_Static_assert(
    sizeof(struct perf_snapshot) == PERF_SNAPSHOT_SIZE,
    "perf_snapshot ABI size changed"
);
_Static_assert(
    offsetof(struct perf_snapshot, syscall_counts) == 96,
    "perf_snapshot syscall_counts offset changed"
);
_Static_assert(
    offsetof(struct perf_snapshot, harts) == 352,
    "perf_snapshot harts offset changed"
);

struct perf_sample {
    uint64_t seq;
    uint64_t timestamp_ns;
    uint64_t pc;
    uint64_t ra;
    uint32_t endpoint;
    uint16_t hart_id;
    uint8_t thread_slot;
    uint8_t flags;
};

_Static_assert(
    sizeof(struct perf_sample) == PERF_SAMPLE_SIZE,
    "perf_sample ABI size changed"
);
_Static_assert(
    _Alignof(struct perf_sample) == 8,
    "perf_sample alignment changed"
);

struct perf_sample_batch {
    uint32_t version;
    uint32_t size;
    uint32_t count;
    uint32_t remaining;
    uint64_t total_samples;
    uint64_t dropped_samples;
    struct perf_sample samples[PERF_DRAIN_MAX];
};

_Static_assert(
    sizeof(struct perf_sample_batch) == PERF_SAMPLE_BATCH_SIZE,
    "perf_sample_batch ABI size changed"
);
_Static_assert(
    offsetof(struct perf_sample_batch, samples) == 32,
    "perf_sample_batch samples offset changed"
);

struct perf_control_req {
    uint32_t version;
    uint32_t op;
    uint32_t period_ticks;
    uint32_t flags;
    uint32_t target_endpoint;
    uint32_t reserved[3];
};

_Static_assert(
    sizeof(struct perf_control_req) == PERF_CONTROL_REQ_SIZE,
    "perf_control_req ABI size changed"
);

struct vm_stats_snapshot {
    uint32_t version;
    uint32_t size;
    uint64_t total_frames;
    uint64_t free_frames;
    uint64_t wired_frames;
    uint64_t dynamic_wired_frames;
    uint64_t dynamic_table_frames;
    uint64_t active_regions;
    uint64_t resident_dynamic_pages;
    uint64_t shared_objects;
    uint64_t shared_object_pages;
    uint64_t mmap_calls;
    uint64_t munmap_calls;
    uint64_t mprotect_calls;
    uint64_t page_faults;
    uint64_t demand_zero_pages;
    uint64_t cow_splits;
    uint64_t cow_promotions;
    uint64_t file_fault_pages;
    uint64_t shared_fault_pages;
    uint64_t fault_kills;
    uint64_t swap_total_pages;
    uint64_t swap_used_pages;
    uint64_t swap_in_pages;
    uint64_t swap_out_pages;
    uint64_t clock_scans;
    uint64_t clock_minor_faults;
    uint64_t mlocked_pages;
    uint64_t oom_kills;
    uint64_t pcache_pages;
    uint64_t pcache_hits;
    uint64_t pcache_misses;
    uint64_t pcache_reclaims;
    uint64_t pcache_invalidations;
};

_Static_assert(
    sizeof(struct vm_stats_snapshot) == VM_STATS_SNAPSHOT_SIZE,
    "vm_stats_snapshot ABI size changed"
);
_Static_assert(
    _Alignof(struct vm_stats_snapshot) == 8,
    "vm_stats_snapshot alignment changed"
);

#endif
