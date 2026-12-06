#ifndef MICROS_KERNEL_TESTS_BLK_BLK_SERVICE_TEST_H
#define MICROS_KERNEL_TESTS_BLK_BLK_SERVICE_TEST_H

#include <stdint.h>

struct micros_hart;
struct micros_trap_frame;

void micros_blk_service_test_run(uint64_t hart_id);
void micros_blk_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

#endif
