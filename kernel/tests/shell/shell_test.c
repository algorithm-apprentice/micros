#include "kernel/tests/shell/shell_test_internal.h"

#include "micros/trap.h"

static struct init_shell_test_context scenario_context;

struct init_shell_test_context *init_shell_test_context_get(void)
{
    return &scenario_context;
}

bool micros_init_shell_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    if (hart == NULL || frame == NULL || frame->scause != 3) {
        return false;
    }
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
    if (frame->sepc == micros_mfs_probe_report_address && frame->a0 == MICROS_INIT_SHELL_REPORT_FILE_CHILD) {
        return init_shell_test_file_child_report(hart, frame);
    }
#endif
    if (frame->sepc != micros_init_shell_report_address) {
        return false;
    }
    return init_shell_test_process_report(hart, frame);
}
