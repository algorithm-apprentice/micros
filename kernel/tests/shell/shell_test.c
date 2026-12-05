#include "kernel/tests/shell/shell_test_internal.h"

#include "micros/trap.h"

_Noreturn void micros_init_shell_test_launch(void)
{
    micros_bootstrap_runtime_launch(&micros_init_shell_test_config);
}

bool micros_init_shell_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    if (
        hart == NULL
        || frame == NULL
        || frame->scause != 3
        || frame->sepc != micros_init_shell_report_address
    ) {
        return false;
    }
    return init_shell_test_process_report(hart, frame);
}
