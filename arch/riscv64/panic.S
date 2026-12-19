#include "arch/riscv64/panic_context.h"

.section .text, "ax", @progbits
.globl panic_entry
.type panic_entry, @function
panic_entry:
    csrrci t0, sstatus, 2
    li a4, 0
    j .Lpanic_common
.size panic_entry, . - panic_entry

.globl trap_panic_entry
.type trap_panic_entry, @function
trap_panic_entry:
    csrrci t0, sstatus, 2
.Lpanic_common:
    addi sp, sp, -PANIC_CONTEXT_SIZE
    sd t0, PANIC_CONTEXT_SSTATUS_OFFSET(sp)

    csrr t0, scause
    sd t0, PANIC_CONTEXT_SCAUSE_OFFSET(sp)
    csrr t0, stval
    sd t0, PANIC_CONTEXT_STVAL_OFFSET(sp)
    csrr t0, sepc
    sd t0, PANIC_CONTEXT_SEPC_OFFSET(sp)

    sd ra, PANIC_CONTEXT_RA_OFFSET(sp)
    addi t0, sp, PANIC_CONTEXT_SIZE
    sd t0, PANIC_CONTEXT_SP_OFFSET(sp)

    mv a5, sp
    call panic_report
1:
    wfi
    j 1b
.size trap_panic_entry, . - trap_panic_entry
