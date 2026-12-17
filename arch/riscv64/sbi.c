#include "arch/riscv64/platform.h"
#include "tests/qemu/terminal_failure_kernel.h"
#include "kernel/diagnostic/panic_control.h"
#include "tests/qemu/panic_trace_kernel.h"
enum {
    SBI_EXT_TIME = 0x54494d45,
    SBI_EXT_IPI = 0x735049,
    SBI_EXT_RFENCE = 0x52464e43,
    SBI_EXT_HSM = 0x48534d,
    SBI_EXT_SYSTEM_RESET = 0x53525354,
    SBI_EXT_DBCN = 0x4442434e,
    SBI_EXT_LEGACY_PUTCHAR = 0x01,
    SBI_SET_TIMER = 0,
    SBI_IPI_SEND_IPI = 0,
    SBI_RFENCE_REMOTE_FENCE_I = 0,
    SBI_RFENCE_REMOTE_SFENCE_VMA = 1,
    SBI_HSM_HART_START = 0,
    SBI_HSM_HART_STOP = 1,
    SBI_HSM_HART_GET_STATUS = 2,
    SBI_SYSTEM_RESET = 0,
    SBI_DBCN_WRITE_BYTE = 2,
};

intptr_t sbi_set_timer(uint64_t absolute_time)
{
    register uintptr_t argument0 __asm__("a0") = absolute_time;
    register uintptr_t value __asm__("a1");
    register uintptr_t function_id __asm__("a6") = SBI_SET_TIMER;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_TIME;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "=r"(value)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    (void)value;
    return (intptr_t)argument0;
}

intptr_t sbi_send_ipi(uint64_t hart_mask, uint64_t hart_mask_base)
{
    register uintptr_t argument0 __asm__("a0") = (uintptr_t)hart_mask;
    register uintptr_t argument1 __asm__("a1") = (uintptr_t)hart_mask_base;
    register uintptr_t function_id __asm__("a6") = SBI_IPI_SEND_IPI;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_IPI;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_remote_fence_i(uint64_t hart_mask, uint64_t hart_mask_base)
{
    register uintptr_t argument0 __asm__("a0") = (uintptr_t)hart_mask;
    register uintptr_t argument1 __asm__("a1") = (uintptr_t)hart_mask_base;
    register uintptr_t function_id __asm__("a6") = SBI_RFENCE_REMOTE_FENCE_I;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_RFENCE;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_remote_sfence_vma(
    uint64_t hart_mask,
    uint64_t hart_mask_base,
    uint64_t start_addr,
    uint64_t size
)
{
    register uintptr_t argument0 __asm__("a0") = (uintptr_t)hart_mask;
    register uintptr_t argument1 __asm__("a1") = (uintptr_t)hart_mask_base;
    register uintptr_t argument2 __asm__("a2") = (uintptr_t)start_addr;
    register uintptr_t argument3 __asm__("a3") = (uintptr_t)size;
    register uintptr_t function_id __asm__("a6") = SBI_RFENCE_REMOTE_SFENCE_VMA;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_RFENCE;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(argument2), "r"(argument3), "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_hart_start(
    uintptr_t hartid,
    uintptr_t start_addr,
    uintptr_t opaque
)
{
    register uintptr_t argument0 __asm__("a0") = hartid;
    register uintptr_t argument1 __asm__("a1") = start_addr;
    register uintptr_t argument2 __asm__("a2") = opaque;
    register uintptr_t function_id __asm__("a6") = SBI_HSM_HART_START;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_HSM;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(argument2), "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_hart_stop(void)
{
    register uintptr_t argument0 __asm__("a0") = 0;
    register uintptr_t argument1 __asm__("a1") = 0;
    register uintptr_t function_id __asm__("a6") = SBI_HSM_HART_STOP;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_HSM;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_hart_get_status(uintptr_t hartid, intptr_t *status_out)
{
    register uintptr_t argument0 __asm__("a0") = hartid;
    register uintptr_t argument1 __asm__("a1") = 0;
    register uintptr_t function_id __asm__("a6") = SBI_HSM_HART_GET_STATUS;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_HSM;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    if (status_out != 0) {
        *status_out = (intptr_t)argument1;
    }
    return (intptr_t)argument0;
}

intptr_t sbi_system_reset(uint32_t reset_type, uint32_t reset_reason)
{
    if (
        reset_type == SBI_RESET_TYPE_SHUTDOWN
        && reset_reason == SBI_RESET_REASON_SYSTEM_FAILURE
        && !micros_panic_claim_reset()
    ) {
        micros_panic_halt();
    }
#ifdef MICROS_BUILD_TERMINAL_FAILURE_TEST
    micros_terminal_test_reset(reset_type, reset_reason);
#endif
#ifdef MICROS_BUILD_PANIC_TRACE_TEST
    micros_panic_trace_test_reset(reset_type, reset_reason);
#endif
    register uintptr_t argument0 __asm__("a0") = reset_type;
    register uintptr_t argument1 __asm__("a1") = reset_reason;
    register uintptr_t function_id __asm__("a6") = SBI_SYSTEM_RESET;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_SYSTEM_RESET;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    return (intptr_t)argument0;
}

intptr_t sbi_debug_console_write_byte(uint8_t byte)
{
    register uintptr_t argument0 __asm__("a0") = (uintptr_t)byte;
    register uintptr_t argument1 __asm__("a1") = 0;
    register uintptr_t function_id __asm__("a6") = SBI_DBCN_WRITE_BYTE;
    register uintptr_t extension_id __asm__("a7") = SBI_EXT_DBCN;

    __asm__ volatile(
        "ecall"
        : "+r"(argument0), "+r"(argument1)
        : "r"(function_id), "r"(extension_id)
        : "memory");

    if ((intptr_t)argument0 != 0) {
        register uintptr_t leg0 __asm__("a0") = (uintptr_t)byte;
        register uintptr_t leg_ext __asm__("a7") = SBI_EXT_LEGACY_PUTCHAR;

        __asm__ volatile(
            "ecall"
            : "+r"(leg0)
            : "r"(leg_ext)
            : "memory");
        return (intptr_t)leg0;
    }
    return 0;
}

uint64_t riscv_read_time(void)
{
    uint64_t time;

    __asm__ volatile("rdtime %0" : "=r"(time));
    return time;
}
