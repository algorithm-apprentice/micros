#include "kernel/tests/irq/irq_routing_test_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/irq/irq_core.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/platform/plic.h"
#include "kernel/tests/irq/irq_routing_test_fixture.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler_core.h"
#include "micros/kernel_memory_map.h"
#include "micros/tty.h"
#include "tests/qemu/irq_routing_protocol.h"

#define MICROS_IRQ_TEST_EXCEPTION_BREAKPOINT UINT64_C(3)

static bool uart_is_physically_drained(void)
{
    volatile uint8_t *uart =
        (volatile uint8_t *)micros_mmio_phys_to_virt(micros_platform_uart_physical_base());

    for (uint64_t attempt = 0; attempt < UINT64_C(1000000); ++attempt) {
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if ((uart[5] & UINT8_C(0x60)) == UINT8_C(0x60)) {
            return true;
        }
    }
    return false;
}

void micros_irq_routing_test_handle_trap(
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
    const struct micros_irq_router *router = micros_irq_runtime_router();
    const struct micros_bootstrap_binding *client;
    struct micros_thread_handle current;

    if (
        hart == NULL
        || frame == NULL
        || frame->scause != MICROS_IRQ_TEST_EXCEPTION_BREAKPOINT
        || frame->sepc != micros_irq_routing_test_report_address
        || bootstrap == NULL
        || objects == NULL
    ) {
        return;
    }
    client = micros_bootstrap_control_find_binding(
        bootstrap, MICROS_IRQ_TEST_CLIENT_SERVICE_ID
    );
    if (
        client == NULL
        || micros_hart_current_thread(
            objects,
            micros_kernel_object_runtime_boot_hart_handle(),
            &current
        ) != MICROS_KERNEL_OBJECT_OK
        || current.slot != client->thread.slot
        || current.generation != client->thread.generation
    ) {
        return;
    }
    if (frame->a0 != MICROS_IRQ_TEST_PASS_MAGIC || frame->a1 != 0) {
        micros_panic_seize();
        uart_write("MICROS_IRQ_ROUTING_TEST_FAIL code=");
        uart_write_hex64(frame->a0);
        uart_write(" detail=");
        uart_write_hex64(frame->a1);
        uart_write("\n");
        uart_flush();
        MICROS_TRAP_PANIC(
            hart->hardware_id, "irq-routing-test-reported-failure", frame
        );
    }
    if (
        vm == NULL
        || registry == NULL
        || grants == NULL
        || router == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || objects->live_process_count != MICROS_IRQ_TEST_SERVICE_COUNT
        || grants->active_count != 0
        || router->active_hook_count != 0
        || !micros_irq_router_validate(router)
        || !uart_console_handoff_is_active()
        || !riscv_external_interrupt_is_enabled()
        || !micros_plic_validate(MICROS_PLIC_ENABLED)
        || micros_bootstrap_runtime_validate() != MICROS_BOOTSTRAP_OK
        || micros_vm_handoff_runtime_validate(bootstrap, registry, objects)
            != MICROS_VM_HANDOFF_OK
        || micros_tty_handoff_runtime_validate(bootstrap, registry, objects)
            != MICROS_TTY_HANDOFF_OK
        || micros_scheduler_core_validate(objects) != MICROS_KERNEL_OBJECT_OK
        || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK
        || micros_frame_ownership_runtime_validate_metadata(objects)
            != MICROS_FRAME_OWNERSHIP_OK
    ) {
        MICROS_TRAP_PANIC(hart->hardware_id, "irq-routing-test-state", frame);
    }
    for (size_t i = 0; i < bootstrap->entry_count; ++i) {
        if (bootstrap->transitions.entries[i].state != MICROS_BOOTSTRAP_SERVICE_READY) {
            MICROS_TRAP_PANIC(
                hart->hardware_id, "irq-routing-test-readiness", frame
            );
        }
    }
    (void)uart_is_physically_drained();
    micros_panic_seize();
    uart_write(MICROS_IRQ_TEST_PASS_MARKER);
    uart_flush();
    (void)sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, SBI_RESET_REASON_NONE);
    MICROS_TRAP_PANIC(hart->hardware_id, "irq-routing-test-shutdown", frame);
}
