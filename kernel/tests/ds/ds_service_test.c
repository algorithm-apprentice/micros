#include "kernel/tests/ds/ds_service_test_internal.h"

_Noreturn void micros_ds_service_test_launch(void)
{
    micros_bootstrap_runtime_launch(&ds_test_runtime_config);
}
