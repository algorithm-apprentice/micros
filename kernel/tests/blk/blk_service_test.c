#include "kernel/tests/blk/blk_service_test_internal.h"

void micros_blk_service_test_run(uint64_t hart_id)
{
    (void)hart_id;
    micros_bootstrap_runtime_launch(&blk_test_runtime_config);
}
