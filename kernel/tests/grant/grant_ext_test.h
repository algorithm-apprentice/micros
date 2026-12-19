#ifndef KERNEL_TESTS_GRANT_GRANT_EXT_TEST_H
#define KERNEL_TESTS_GRANT_GRANT_EXT_TEST_H

#include <stdbool.h>
#include <stdint.h>

struct hart;
struct trap_frame;

_Noreturn void grant_ext_test_run(uint64_t hart_id);

bool grant_ext_test_handle_trap(
    struct hart *hart,
    struct trap_frame *frame
);

#endif
