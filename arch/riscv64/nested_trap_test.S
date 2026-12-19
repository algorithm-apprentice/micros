#include "arch/riscv64/trap_context.h"

.section .text, "ax", @progbits
.globl nested_trap_test_trigger
.type nested_trap_test_trigger, @function
nested_trap_test_trigger:
    li t0, RISCV_SSTATUS_SUM
    csrs sstatus, t0
    li tp, 0x4e45535445445450
.globl nested_trap_test_outer_fault
nested_trap_test_outer_fault:
    .4byte 0xc0001073
.Lnested_trap_test_returned:
    wfi
    j .Lnested_trap_test_returned
.size nested_trap_test_trigger, . - nested_trap_test_trigger

.section .bss.nested_trap_test, "aw", @nobits
.balign 16
.globl nested_trap_test_emergency_stack_bottom
nested_trap_test_emergency_stack_bottom:
    .skip 4 * 1024
.globl nested_trap_test_emergency_stack_top
nested_trap_test_emergency_stack_top:
