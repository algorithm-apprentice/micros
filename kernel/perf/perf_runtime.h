#ifndef KERNEL_PERF_RUNTIME_H
#define KERNEL_PERF_RUNTIME_H

#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "micros/kernel_objects.h"
#include "micros/perf.h"

void perf_runtime_record_syscall(
    const struct hart *hart,
    uint64_t syscall_op
);

void perf_runtime_record_ext_irq(
    const struct hart *hart
);

void perf_runtime_record_soft_irq(
    const struct hart *hart
);

void perf_runtime_record_context_switch(
    const struct hart *hart
);

void perf_runtime_record_thread_enter(
    const struct hart *hart,
    struct thread_handle next_thread
);

void perf_runtime_record_idle_enter(
    const struct hart *hart
);

void perf_runtime_record_page_fault(
    const struct hart *hart
);

void perf_runtime_record_tlb_shootdown(
    const struct hart *hart
);

void perf_runtime_record_timer_tick(
    const struct hart *hart,
    const struct trap_frame *frame,
    uint32_t sample_mode
);

#endif
