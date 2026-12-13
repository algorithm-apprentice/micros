#ifndef MICROS_KERNEL_PERF_RUNTIME_H
#define MICROS_KERNEL_PERF_RUNTIME_H

#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "micros/kernel_objects.h"
#include "micros/perf.h"

void micros_perf_runtime_record_syscall(
    const struct micros_hart *hart,
    uint64_t syscall_op
);

void micros_perf_runtime_record_ext_irq(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_soft_irq(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_context_switch(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_thread_enter(
    const struct micros_hart *hart,
    struct micros_thread_handle next_thread
);

void micros_perf_runtime_record_idle_enter(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_page_fault(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_tlb_shootdown(
    const struct micros_hart *hart
);

void micros_perf_runtime_record_timer_tick(
    const struct micros_hart *hart,
    const struct micros_trap_frame *frame,
    uint32_t sample_mode
);

#endif
