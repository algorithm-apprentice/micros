#ifndef MICROS_KERNEL_PERF_CORE_H
#define MICROS_KERNEL_PERF_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/perf.h"

struct micros_perf_state {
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
    uint32_t hart_tick_div[MICROS_HART_CAPACITY];
    struct micros_thread_handle last_thread[MICROS_HART_CAPACITY];
    uint64_t syscall_counts[MICROS_PERF_SYSCALL_SLOTS];
    struct micros_perf_hart_info harts[MICROS_HART_CAPACITY];
    struct micros_perf_sample ring[MICROS_PERF_SAMPLE_RING_CAPACITY];
};

void micros_perf_initialize(
    struct micros_perf_state *state,
    uint64_t boot_counter
);

void micros_perf_record_syscall(
    struct micros_perf_state *state,
    size_t hart_slot,
    uint64_t syscall_op
);

void micros_perf_record_ext_irq(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_soft_irq(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_context_switch(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_thread_enter(
    struct micros_perf_state *state,
    size_t hart_slot,
    struct micros_thread_handle next_thread
);

void micros_perf_record_idle_enter(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_page_fault(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_tlb_shootdown(
    struct micros_perf_state *state,
    size_t hart_slot
);

void micros_perf_record_timer_tick(
    struct micros_perf_state *state,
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
    struct micros_perf_state *state,
    const struct micros_perf_control_req *req
);

bool micros_perf_snapshot(
    const struct micros_perf_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t now_counter,
    struct micros_perf_snapshot *out
);

bool micros_perf_drain_peek(
    const struct micros_perf_state *state,
    uint32_t max_samples,
    struct micros_perf_sample_batch *batch_out
);

bool micros_perf_drain_commit(
    struct micros_perf_state *state,
    uint32_t count
);

struct micros_perf_state *micros_perf_runtime_state(void);

#endif
