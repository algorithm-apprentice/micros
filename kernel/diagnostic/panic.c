#include "micros/panic.h"
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/diagnostic/panic_control.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/irq/irq_runtime.h"
#include "kernel/platform/plic.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/diagnostic/diagnostic_history.h"
#include "kernel/diagnostic/panic_trace.h"
#ifndef MICROS_VERSION
#error "MICROS_VERSION must be defined by the build"
#endif

static bool panic_seizure_failure_emitted;

static void write_history_byte(uint8_t value)
{
    static const char digits[] = "0123456789abcdef";
    char pair[3];

    pair[0] = digits[value >> 4];
    pair[1] = digits[value & 15];
    pair[2] = '\0';
    uart_write(pair);
}

void diagnostic_panic_report(void)
{
    int32_t size = diagnostic_panic_size();
    uint32_t offset = 0;

    if (size < 0) {
        uart_write("MICROS_DIAGNOSTIC_HISTORY state=unavailable bytes=0x0000000000000000\n");
        return;
    }
    uart_write("MICROS_DIAGNOSTIC_HISTORY state=retained bytes=");
    uart_write_hex64((uint64_t)(uint32_t)size);
    uart_write("\n");
    while (offset < (uint32_t)size) {
        uint32_t chunk = 0;

        uart_write("MICROS_DIAGNOSTIC_HISTORY_DATA offset=");
        uart_write_hex64(offset);
        uart_write(" data=");
        while (chunk < 32 && offset < (uint32_t)size) {
            uint8_t byte = diagnostic_panic_byte(offset);

            write_history_byte(byte);
            ++offset;
            ++chunk;
        }
        uart_write("\n");
    }
}

void panic_seize(void)
{
    bool plic_disabled;
    bool tty_panicked;

    (void)riscv_irq_save();
    riscv_external_interrupt_disable();
    irq_runtime_panic_disable();
    plic_disabled = plic_panic_disable();
    tty_panicked = (
        tty_handoff_runtime_panic()
            == TTY_HANDOFF_OK
    );
    if (uart_panic_seize()) {
        uart_write("MICROS_CONSOLE_METADATA_REPAIRED\n");
    }
    if (
        (!plic_disabled || !tty_panicked)
        && !panic_seizure_failure_emitted
    ) {
        uart_write("MICROS_PANIC_SEIZURE_FAILURE plic=");
        uart_write(plic_disabled ? "disabled" : "failed");
        uart_write(" tty=");
        uart_write(tty_panicked ? "panic" : "failed");
        uart_write("\n");
        uart_flush();
        panic_seizure_failure_emitted = true;
    }
}

static _Noreturn void panic_report_claimed(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line,
    const struct trap_frame *trap_frame,
    const struct panic_machine_context *context
)
{
    panic_seize();

    uart_write("MICROS_PANIC reason=");
    uart_write(reason);
    uart_write("\n");

    uart_write("MICROS_PANIC_BUILD version=" MICROS_VERSION "\n");

    uart_write("MICROS_PANIC_SOURCE file=");
    uart_write(file);
    uart_write(" line=");
    uart_write_hex64(line);
    uart_write("\n");

    uart_write("MICROS_PANIC_HART mode=S id=");
    uart_write_hex64(hart_id);
    uart_write("\n");

    uart_write("MICROS_PANIC_MACHINE sstatus=");
    uart_write_hex64(context->sstatus);
    uart_write(" scause=");
    uart_write_hex64(context->scause);
    uart_write(" stval=");
    uart_write_hex64(context->stval);
    uart_write(" sepc=");
    uart_write_hex64(context->sepc);
    uart_write(" ra=");
    uart_write_hex64(context->ra);
    uart_write(" sp=");
    uart_write_hex64(context->sp);
    uart_write("\n");

    if (trap_frame != NULL) {
        uart_write("MICROS_TRAP_CONTEXT origin=");
        if (
            (trap_frame->sstatus & RISCV_SSTATUS_SPP) != 0
        ) {
            uart_write("S");
        } else {
            uart_write("U");
        }
        uart_write(" sstatus=");
        uart_write_hex64(trap_frame->sstatus);
        uart_write(" scause=");
        uart_write_hex64(trap_frame->scause);
        uart_write(" stval=");
        uart_write_hex64(trap_frame->stval);
        uart_write(" sepc=");
        uart_write_hex64(trap_frame->sepc);
        uart_write(" ra=");
        uart_write_hex64(trap_frame->ra);
        uart_write(" sp=");
        uart_write_hex64(trap_frame->sp);
        uart_write("\n");
    }

    panic_trace_report();
    diagnostic_panic_report();
    uart_flush();
    (void)sbi_system_reset(
        SBI_RESET_TYPE_SHUTDOWN,
        SBI_RESET_REASON_SYSTEM_FAILURE
    );
    (void)sbi_system_reset(
        SBI_RESET_TYPE_COLD_REBOOT,
        SBI_RESET_REASON_SYSTEM_FAILURE
    );

    uart_write("MICROS_TEST_FAILURE sbi-system-reset-returned\n");
    uart_flush();
    for (;;) {
        __asm__ volatile("wfi");
    }
}

_Noreturn void panic_report(
    uintptr_t hart_id,
    const char *reason,
    const char *file,
    uint32_t line,
    const struct trap_frame *trap_frame,
    const struct panic_machine_context *context
)
{
    if (!panic_claim_first()) {
        panic_terminate_no_console();
    }
    panic_report_claimed(hart_id, reason, file, line, trap_frame, context);
}
