#include "kernel/tests/rs/rs_service_test_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/platform.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/tests/rs/rs_service_test_fixture.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler_core.h"
#include "tests/qemu/rs_service_protocol.h"

#define MICROS_RS_TEST_EXCEPTION_BREAKPOINT UINT64_C(3)

void micros_rs_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();
    const struct micros_vm_handoff_state *vm =
        micros_vm_handoff_runtime_state();
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    const struct micros_grant_registry *grants =
        micros_grant_runtime_registry();
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    const struct micros_bootstrap_binding *controller;
    const struct micros_privilege_profile *rs_profile = NULL;
    struct micros_thread_handle current;
    size_t index;

    if (
        hart == NULL
        || frame == NULL
        || frame->scause != MICROS_RS_TEST_EXCEPTION_BREAKPOINT
        || frame->sepc != micros_rs_service_test_report_address
        || bootstrap == NULL
        || objects == NULL
    ) {
        return;
    }
    controller = micros_bootstrap_control_find_binding(
        bootstrap,
        MICROS_RS_TEST_CONTROLLER_SERVICE_ID
    );
    if (
        controller == NULL
        || micros_hart_current_thread(
            objects,
            micros_kernel_object_runtime_boot_hart_handle(),
            &current
        ) != MICROS_KERNEL_OBJECT_OK
        || current.slot != controller->thread.slot
        || current.generation != controller->thread.generation
    ) {
        return;
    }
    if (frame->a0 != MICROS_RS_TEST_REPORT_MAGIC || frame->a1 != 0) {
        uart_write("MICROS_RS_TEST_FAIL code=");
        uart_write_hex64(frame->a0);
        uart_write(" detail=");
        uart_write_hex64(frame->a1);
        uart_write("\n");
        MICROS_TRAP_PANIC(
            hart->hardware_id,
            "rs-service-test-reported-failure",
            frame
        );
    }
    if (
        vm == NULL
        || registry == NULL
        || grants == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || micros_privilege_profile_resolve(
            registry,
            MICROS_PRIVILEGE_PROFILE_RS,
            &rs_profile
        ) != MICROS_ENDPOINT_OK
        || rs_profile->kernel_operations != 0
        || objects->live_process_count != MICROS_RS_TEST_SERVICE_COUNT
        || grants->active_count != 0
        || micros_bootstrap_runtime_validate() != MICROS_BOOTSTRAP_OK
        || micros_vm_handoff_runtime_validate(bootstrap, registry, objects)
            != MICROS_VM_HANDOFF_OK
        || micros_scheduler_core_validate(objects) != MICROS_KERNEL_OBJECT_OK
        || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK
        || micros_frame_ownership_runtime_validate_metadata(objects)
            != MICROS_FRAME_OWNERSHIP_OK
    ) {
        MICROS_TRAP_PANIC(hart->hardware_id, "rs-service-test-state", frame);
    }
    for (index = 0; index < bootstrap->entry_count; ++index) {
        if (
            bootstrap->transitions.entries[index].state
                != MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            MICROS_TRAP_PANIC(
                hart->hardware_id,
                "rs-service-test-readiness",
                frame
            );
        }
    }
    {
        size_t reaped_workers = 0;

        for (index = MICROS_RS_TEST_SERVICE_COUNT; index < MICROS_PROCESS_CAPACITY; ++index) {
            if (
                objects->processes[index].slot_state == MICROS_KERNEL_OBJECT_SLOT_FREE
                && objects->processes[index].generation >= 1
            ) {
                ++reaped_workers;
            }
        }
        if (reaped_workers != 4) {
            MICROS_TRAP_PANIC(
                hart->hardware_id,
                "rs-service-test-reaped-workers",
                frame
            );
        }
    }
    uart_write(MICROS_RS_TEST_PASS);
    (void)sbi_system_reset(
        SBI_RESET_TYPE_SHUTDOWN,
        SBI_RESET_REASON_NONE
    );
    for (;;) {
        __asm__ volatile("wfi");
    }
}
