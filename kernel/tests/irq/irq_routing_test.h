#ifndef KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_H
#define KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_H

#include <stdint.h>

struct hart;
struct trap_frame;

void irq_routing_test_run(uint64_t hart_id);

void irq_routing_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
