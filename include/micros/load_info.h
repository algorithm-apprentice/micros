#ifndef MICROS_LOAD_INFO_H
#define MICROS_LOAD_INFO_H

#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_LOAD_INFO_VERSION = 1,
    MICROS_LOAD_HISTORY_SLOTS = 64,
    MICROS_LOAD_FIXED_SCALE = 65536,
    MICROS_LOAD_INFO_SIZE = 256,
    MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION = 1,
    MICROS_KERNEL_PROCESS_NAME_CAPACITY = 16,
    MICROS_KERNEL_PROCESS_INFO_SIZE = 56,
    MICROS_KERNEL_SYSTEM_SNAPSHOT_CAPACITY = 64,
    MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE = 3648,
};

#define MICROS_LOAD_SAMPLE_INTERVAL_TICKS UINT64_C(1000000)
#define MICROS_LOAD_EXP_1M UINT64_C(65427)
#define MICROS_LOAD_EXP_5M UINT64_C(65514)
#define MICROS_LOAD_EXP_15M UINT64_C(65529)

/* Live runtime capability bits reported by PM in micros_load_info.runtime_features (ADR-0255). */
#define MICROS_RUNTIME_FEATURE_NET_IPV6        UINT64_C(0x0000000000000001)
#define MICROS_RUNTIME_FEATURE_NET_RAW_SOCKETS UINT64_C(0x0000000000000002)

struct micros_load_info {
    uint32_t version;
    uint32_t size;
    uint32_t fixed_scale;
    uint32_t history_capacity;
    uint32_t current_runnable;
    uint32_t last_slot;
    uint32_t live_processes;
    uint32_t live_threads;
    uint64_t sample_count;
    uint64_t sample_interval_ticks;
    uint64_t last_sample_counter;
    uint64_t uptime_ns;
    uint64_t idle_ns;
    uint64_t kernel_ns;
    uint32_t avg_1m;
    uint32_t avg_5m;
    uint32_t avg_15m;
    uint32_t online_harts;
    uint64_t total_frames;
    uint64_t free_frames;
    uint64_t runtime_features;
    uint64_t reserved1;
    uint16_t history[MICROS_LOAD_HISTORY_SLOTS];
};

_Static_assert(
    sizeof(struct micros_load_info) == MICROS_LOAD_INFO_SIZE,
    "micros_load_info ABI size changed"
);
_Static_assert(
    offsetof(struct micros_load_info, history) == 128,
    "micros_load_info history offset changed"
);

struct micros_kernel_process_info {
    uint32_t endpoint;
    uint32_t privilege_profile;
    uint32_t runtime_flags;
    uint8_t priority;
    uint8_t thread_count;
    uint8_t ready_linked;
    uint8_t name_length;
    uint32_t cpu_ms;
    uint32_t rss_kib;
    uint32_t voluntary_switches;
    uint32_t involuntary_switches;
    uint64_t reserved0;
    uint8_t name[MICROS_KERNEL_PROCESS_NAME_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_kernel_process_info) == MICROS_KERNEL_PROCESS_INFO_SIZE,
    "micros_kernel_process_info ABI size changed"
);

struct micros_kernel_system_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t record_count;
    uint32_t live_threads;
    uint64_t uptime_ns;
    uint64_t reserved[5];
    struct micros_kernel_process_info records[MICROS_KERNEL_SYSTEM_SNAPSHOT_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_kernel_system_snapshot) == MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE,
    "micros_kernel_system_snapshot ABI size changed"
);
_Static_assert(
    offsetof(struct micros_kernel_system_snapshot, records) == 64,
    "micros_kernel_system_snapshot records offset changed"
);

#endif
