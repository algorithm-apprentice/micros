#include "kernel/tests/mfs/mfs_service_test.h"

#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "tests/qemu/mfs_service_protocol.h"

extern const struct micros_bootstrap_runtime_config micros_mfs_test_config;
extern const uint64_t micros_mfs_service_test_report_address;

_Noreturn void micros_mfs_service_test_launch(void)
{
    micros_bootstrap_runtime_launch(&micros_mfs_test_config);
}

void micros_mfs_service_test_handle_trap(struct micros_hart *hart, struct micros_trap_frame *frame)
{
    const struct micros_bootstrap_control_state *bootstrap;
    const struct micros_bootstrap_binding *client;
    const struct micros_kernel_objects *objects;
    const struct micros_grant_registry *grants;
    const struct micros_endpoint_registry *endpoints;
    const struct micros_privilege_profile *profile;
    const struct micros_vm_handoff_state *vm;
    struct micros_thread_handle current;

    if (frame->scause != 3 || frame->sepc != micros_mfs_service_test_report_address) {
        return;
    }
    bootstrap = micros_bootstrap_runtime_state();
    objects = micros_kernel_object_runtime_registry();
    if (bootstrap == NULL || objects == NULL) {
        return;
    }
    client = micros_bootstrap_control_find_binding(bootstrap, MICROS_MFS_TEST_CLIENT);
    if (client == NULL || micros_hart_current_thread(objects, micros_kernel_object_runtime_boot_hart_handle(),
            &current) != MICROS_KERNEL_OBJECT_OK || current.slot != client->thread.slot
        || current.generation != client->thread.generation) {
        return;
    }
    if (frame->a1 != 0 || (frame->a0 != MICROS_MFS_TEST_DIRTY && frame->a0 != MICROS_MFS_TEST_CLEAN)) {
        uart_write("MICROS_MFS_TEST_FAILURE step=");
        uart_write_hex64(frame->a1);
        uart_write("\n");
        MICROS_TRAP_PANIC(hart->hardware_id, "mfs-service-test-report", frame);
    }
    grants = micros_grant_runtime_registry();
    endpoints = micros_ipc_runtime_registry();
    vm = micros_vm_handoff_runtime_state();
    if (grants == NULL || grants->active_count != 0 || endpoints == NULL || vm == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || micros_privilege_profile_resolve(endpoints, MICROS_PRIVILEGE_PROFILE_MFS, &profile) != MICROS_ENDPOINT_OK
        || profile->kernel_operations != 0 || objects->live_process_count != MICROS_MFS_TEST_SERVICE_COUNT
        || micros_bootstrap_runtime_validate() != MICROS_BOOTSTRAP_OK
        || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK) {
        MICROS_TRAP_PANIC(hart->hardware_id, "mfs-service-test-invariants", frame);
    }
    if (frame->a0 == MICROS_MFS_TEST_DIRTY) {
        uart_write(MICROS_MFS_TEST_CUT_MARKER "\n");
        uart_flush();
        /* The host ends this VM after the exact serial boundary. */
        for (;;) {
            __asm__ volatile("wfi");
        }
    }
    uart_write(MICROS_MFS_TEST_PASS "\n");
    uart_flush();
    (void)sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, SBI_RESET_REASON_NONE);
    MICROS_TRAP_PANIC(hart->hardware_id, "mfs-service-test-shutdown", frame);
}
