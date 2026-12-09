#ifndef MICROS_KERNEL_LOAD_ACCOUNTING_H
#define MICROS_KERNEL_LOAD_ACCOUNTING_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/kernel_objects.h"
#include "micros/load_info.h"

struct micros_load_accounting_state {
    bool initialized;
    uint8_t reserved0[3];
    uint32_t last_slot;
    uint64_t boot_counter;
    uint64_t sample_interval_ticks;
    uint64_t last_sample_counter;
    uint64_t sample_count;
    uint32_t avg_1m;
    uint32_t avg_5m;
    uint32_t avg_15m;
    uint32_t reserved1;
    uint16_t history[MICROS_LOAD_HISTORY_SLOTS];
};

void micros_load_accounting_initialize(
    struct micros_load_accounting_state *state,
    uint64_t boot_counter,
    uint64_t sample_interval_ticks
);

uint32_t micros_load_accounting_count_runnable(
    const struct micros_kernel_objects *objects
);

void micros_load_accounting_record_sample(
    struct micros_load_accounting_state *state,
    uint32_t runnable,
    uint64_t sample_counter
);

void micros_load_accounting_on_tick(
    struct micros_load_accounting_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t counter
);

bool micros_load_accounting_snapshot(
    const struct micros_load_accounting_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t now_counter,
    struct micros_load_info *out
);

/* Global runtime state helpers for kernel timer/syscall hooks. */
struct micros_load_accounting_state *micros_load_accounting_runtime_state(void);

#endif
