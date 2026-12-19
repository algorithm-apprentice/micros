#ifndef KERNEL_PERF_CORE_H
#define KERNEL_PERF_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/perf.h"

struct perf_state {
    bool initialized;
    uint8_t reserved0[3];
    uint32_t sampler_enabled;
    uint32_t sampler_period_ticks;
    uint32_t sampler_flags;
    micros_endpoint_t sampler_target_endpoint;
    uint32_t ring_head;
    uint32_t ring_count;
    uint32_t reserved1;
    uint64_t boot_counter;
    uint64_t next_seq;
    uint64_t total_samples;
    uint64_t dropped_samples;
    uint32_t hart_tick_div[HART_CAPACITY];
    struct micros_thread_handle last_thread[HART_CAPACITY];
    uint64_t syscall_counts[PERF_SYSCALL_SLOTS];
    struct perf_hart_info harts[HART_CAPACITY];
    struct perf_sample ring[PERF_SAMPLE_RING_CAPACITY];
};

void perf_initialize(
    struct perf_state *state,
    uint64_t boot_counter
);

void perf_record_syscall(
    struct perf_state *state,
    size_t hart_slot,
    uint64_t syscall_op
);

void perf_record_ext_irq(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_soft_irq(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_context_switch(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_thread_enter(
    struct perf_state *state,
    size_t hart_slot,
    struct micros_thread_handle next_thread
);

void perf_record_idle_enter(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_page_fault(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_tlb_shootdown(
    struct perf_state *state,
    size_t hart_slot
);

void perf_record_timer_tick(
    struct perf_state *state,
    size_t hart_slot,
    uint32_t hart_id,
    uint64_t now_counter,
    uint64_t pc,
    uint64_t ra,
    micros_endpoint_t endpoint,
    uint8_t thread_slot,
    uint32_t sample_mode
);

bool micros_perf_control(
    struct perf_state *state,
    const struct perf_control_req *req
);

bool perf_snapshot(
    const struct perf_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t now_counter,
    struct perf_snapshot *out
);

bool perf_drain_peek(
    const struct perf_state *state,
    uint32_t max_samples,
    struct perf_sample_batch *batch_out
);

bool perf_drain_commit(
    struct perf_state *state,
    uint32_t count
);

struct perf_state *micros_perf_runtime_state(void);

#endif
