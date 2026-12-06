#include "kernel/tests/sched/sched_service_test_internal.h"

_Noreturn void micros_sched_service_test_launch(void)
{
    micros_bootstrap_runtime_launch(&sched_test_runtime_config);
}
