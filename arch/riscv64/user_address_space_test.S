#include "arch/riscv64/trap_context.h"

.section .text, "ax", @progbits
.balign 4
.globl user_address_space_sum_fault_trigger
.type user_address_space_sum_fault_trigger, @function
user_address_space_sum_fault_trigger:
    li t0, RISCV_SSTATUS_SUM
    csrc sstatus, t0
.globl user_address_space_sum_fault
user_address_space_sum_fault:
    ld t1, 0(a0)
.globl user_address_space_sum_resume
user_address_space_sum_resume:
    ret
.size user_address_space_sum_fault_trigger, . - user_address_space_sum_fault_trigger

.balign 4
.globl user_address_space_sum_load
.type user_address_space_sum_load, @function
user_address_space_sum_load:
    li t0, RISCV_SSTATUS_SUM
    csrs sstatus, t0
    ld a0, 0(a0)
    csrc sstatus, t0
    ret
.size user_address_space_sum_load, . - user_address_space_sum_load
