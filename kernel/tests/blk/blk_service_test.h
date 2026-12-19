#ifndef KERNEL_TESTS_BLK_BLK_SERVICE_TEST_H
#define KERNEL_TESTS_BLK_BLK_SERVICE_TEST_H

#include <stdint.h>

struct hart;
struct trap_frame;

void blk_service_test_run(uint64_t hart_id);
void blk_service_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
