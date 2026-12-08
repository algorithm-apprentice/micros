#include "tests/host/runtime_test_internal.h"

int main(void)
{
    if (
        !test_ipc_wrappers()
        || !test_grant_wrappers()
        || !test_irq_wrappers()
        || !test_ipc_async_wrappers()
        || !test_ipc_filter_wrappers()
        || !test_grant_ext_wrappers()
        || !test_bootstrap_launcher_console_begin()
        || !test_memory_support()
    ) {
        return 1;
    }
    return 0;
}
