#include "kernel/tests/ds/ds_service_test_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/memory/user_address_space_internal.h"
#include "kernel/platform/plic.h"
#include "kernel/tests/ds/ds_service_test_fixture.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/kernel_memory_map.h"
#include "micros/tty.h"
#include "tests/qemu/ds_service_protocol.h"

#define MICROS_DS_TEST_EXCEPTION_BREAKPOINT UINT64_C(3)
#define MICROS_DS_TEST_UART_LSR UINT8_C(5)
#define MICROS_DS_TEST_UART_LSR_THRE UINT8_C(0x20)
#define MICROS_DS_TEST_UART_LSR_TEMT UINT8_C(0x40)
#define MICROS_DS_TEST_UART_DRAIN_LIMIT UINT64_C(1000000)

static bool uart_is_physically_drained(void)
{
    volatile uint8_t *uart =
        (volatile uint8_t *)micros_mmio_phys_to_virt(micros_platform_uart_physical_base());
    uint64_t attempt;

    for (attempt = 0; attempt < MICROS_DS_TEST_UART_DRAIN_LIMIT; ++attempt) {
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if (
            (
                uart[MICROS_DS_TEST_UART_LSR]
                & (MICROS_DS_TEST_UART_LSR_THRE | MICROS_DS_TEST_UART_LSR_TEMT)
            )
            == (MICROS_DS_TEST_UART_LSR_THRE | MICROS_DS_TEST_UART_LSR_TEMT)
        ) {
            return true;
        }
    }
    return false;
}

void micros_ds_service_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();
    const struct micros_vm_handoff_state *vm =
        micros_vm_handoff_runtime_state();
    const struct micros_tty_handoff_runtime_state *tty =
        micros_tty_handoff_runtime_state();
    const struct micros_endpoint_registry *registry =
        micros_ipc_runtime_registry();
    const struct micros_grant_registry *grants =
        micros_grant_runtime_registry();
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    const struct micros_bootstrap_binding *controller;
    struct micros_thread_handle current;
    size_t index;

    if (
        hart == NULL
        || frame == NULL
        || frame->scause != MICROS_DS_TEST_EXCEPTION_BREAKPOINT
        || frame->sepc != micros_ds_service_test_report_address
        || bootstrap == NULL
        || objects == NULL
    ) {
        return;
    }
    controller = micros_bootstrap_control_find_binding(
        bootstrap,
        MICROS_DS_TEST_CONTROLLER_SERVICE_ID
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
    if (frame->a0 != MICROS_DS_TEST_REPORT_MAGIC || frame->a1 != 0) {
        MICROS_TRAP_PANIC(hart->hardware_id, "ds-service-test-reported-failure", frame);
    }
    if (
        vm == NULL
        || tty == NULL
        || registry == NULL
        || grants == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || tty->handoff.console_phase != MICROS_TTY_CONSOLE_OWNED
        || tty->handoff.route_phase != MICROS_TTY_ROUTE_IDLE
        || tty->handoff.claimed_source != 0
        || tty->handoff.deadline_armed
        || tty->service_id != MICROS_DS_TEST_TTY_SERVICE_ID
        || !uart_console_handoff_is_active()
        || !riscv_external_interrupt_is_enabled()
        || !micros_plic_validate(MICROS_PLIC_ENABLED)
        || grants->active_count != 0
        || micros_bootstrap_runtime_validate() != MICROS_BOOTSTRAP_OK
        || micros_vm_handoff_runtime_validate(bootstrap, registry, objects)
            != MICROS_VM_HANDOFF_OK
        || micros_tty_handoff_runtime_validate(bootstrap, registry, objects)
            != MICROS_TTY_HANDOFF_OK
        || micros_user_address_space_validate_tty_uart_mapping(
            tty->process,
            tty->root_physical_address
        ) != MICROS_USER_ADDRESS_SPACE_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK
        || !uart_is_physically_drained()
    ) {
        MICROS_TRAP_PANIC(hart->hardware_id, "ds-service-test-state", frame);
    }
    for (index = 0; index < bootstrap->entry_count; ++index) {
        if (
            bootstrap->transitions.entries[index].state
                != MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            MICROS_TRAP_PANIC(
                hart->hardware_id,
                "ds-service-test-readiness",
                frame
            );
        }
    }
    (void)sbi_system_reset(
        SBI_RESET_TYPE_SHUTDOWN,
        SBI_RESET_REASON_NONE
    );
    for (;;) {
        __asm__ volatile("wfi");
    }
}
