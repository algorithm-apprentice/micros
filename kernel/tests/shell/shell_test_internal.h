#ifndef KERNEL_SHELL_TEST_INTERNAL_H
#define KERNEL_SHELL_TEST_INTERNAL_H

#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/tests/shell/shell_test.h"
#include "kernel/tests/shell/shell_test_fixture.h"
#include "tests/qemu/elf_spawn_resources.h"

enum init_shell_test_phase {
    INIT_SHELL_TEST_BASELINE = 0,
    INIT_SHELL_TEST_FINAL,
};

struct init_shell_test_context {
    enum init_shell_test_phase phase;
    uint32_t report_attempts;
    uint64_t retry_deadline_ticks;
    struct process_handle init_process;
    endpoint_t init_endpoint;
#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
    bool file_leaves_checked;
#endif
    struct elf_spawn_resources baseline;
    struct elf_spawn_resources current;
};

struct init_shell_test_context *init_shell_test_context_get(void);
bool init_shell_test_read_process(
    struct process_handle process,
    uint64_t address,
    void *destination,
    size_t size,
    uint32_t permissions
);
bool init_shell_test_current_process(
    struct process_handle *process,
    endpoint_t *endpoint
);
bool init_shell_test_runtime_state_valid(void);
bool init_shell_test_live_roots_valid(void);
bool init_shell_test_runtime_valid(void);
bool init_shell_test_capture_kernel(
    struct elf_spawn_kernel_resources *snapshot
);
bool init_shell_test_capture_services(
    struct elf_spawn_service_resources *snapshot
);
bool init_shell_test_services_idle(
    const struct elf_spawn_service_resources *snapshot,
    endpoint_t init_endpoint
);
bool init_shell_test_process_report(
    struct hart *hart,
    struct trap_frame *frame
);

#if defined(MICROS_BUILD_MFS_ROOT) && !defined(MICROS_BUILD_FULL_OS)
bool init_shell_test_file_child_report(struct hart *hart, struct trap_frame *frame);
#endif

#endif
