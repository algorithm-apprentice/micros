#include "kernel/tests/rs/rs_service_test_internal.h"

_Noreturn void rs_service_test_launch(void)
{
    micros_bootstrap_runtime_launch(&rs_test_runtime_config);
}
