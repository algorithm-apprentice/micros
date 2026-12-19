#include "kernel/tests/ramfs/ramfs_service_test_internal.h"

_Noreturn void ramfs_service_test_launch(void)
{
    bootstrap_runtime_launch(&ramfs_test_runtime_config);
}
