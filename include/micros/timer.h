#ifndef TIMER_H
#define TIMER_H

#include <stdbool.h>
#include <stdint.h>

struct micros_hart;

enum timer_interrupt_result {
    TIMER_INTERRUPT_HANDLED,
    TIMER_INTERRUPT_HANDLED_SPURIOUS,
    TIMER_INTERRUPT_INACTIVE,
    TIMER_INTERRUPT_TICK_OVERFLOW,
    TIMER_INTERRUPT_REARM_FAILED,
};

bool timer_initialize(struct micros_hart *hart);
bool timer_start(struct micros_hart *hart, uint64_t interval);
bool timer_stop(struct micros_hart *hart);
bool timer_prepare_return(struct micros_hart *hart);
uint64_t timer_ticks(const struct micros_hart *hart);
enum timer_interrupt_result timer_handle_interrupt(
    struct micros_hart *hart
);

#ifdef MICROS_BUILD_TIMER_TEST
bool timer_run_self_test(
    struct micros_hart *hart,
    uint64_t interval,
    uint64_t stop_after
);
#endif

#ifdef MICROS_BUILD_SCHEDULER_TEST
void timer_test_fail_next_program(void);
void timer_test_delay_next_program(uint64_t counter_ticks);
uint64_t timer_test_program_attempts(void);
uint64_t timer_test_last_program_counter(void);
#endif

#endif
