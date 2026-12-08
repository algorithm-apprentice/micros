#ifndef MICROS_KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_H
#define MICROS_KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_H

#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

void micros_irq_routing_test_run(uint64_t hart_id);

void micros_irq_routing_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
