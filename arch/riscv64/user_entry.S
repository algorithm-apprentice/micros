#include "arch/riscv64/trap_context.h"

.section .text, "ax", @progbits
.balign 4
.globl riscv_exit_user_trap
.type riscv_exit_user_trap, @function
riscv_exit_user_trap:
    /* a0 = struct micros_hart * (restored to sscratch)
     * a1 = const struct micros_user_context * (per-hart private buffer)
     * a2 = uint32_t *old_stack_busy (NULL if unchanged or coming from idle)
     * a3 = uint32_t *new_stack_busy (NULL if unchanged) */
    beqz a2, 1f
    fence rw, w
    sw zero, 0(a2)
1:
    beqz a3, 3f
    li t1, 1
2:
    amoswap.w.aq t0, t1, (a3)
    bnez t0, 2b
3:
    csrw sscratch, a0
    mv a0, a1
    j riscv_enter_user
.size riscv_exit_user_trap, . - riscv_exit_user_trap

.globl riscv_enter_user
.type riscv_enter_user, @function
riscv_enter_user:
    mv t5, a0

    ld t0, TRAP_CONTEXT_SSTATUS_OFFSET(t5)
    andi t0, t0, -3
    csrw sstatus, t0
    ld t0, TRAP_CONTEXT_SEPC_OFFSET(t5)
    csrw sepc, t0

    ld ra, TRAP_CONTEXT_RA_OFFSET(t5)
    ld gp, TRAP_CONTEXT_GP_OFFSET(t5)
    ld tp, TRAP_CONTEXT_TP_OFFSET(t5)
    ld t0, TRAP_CONTEXT_T0_OFFSET(t5)
    ld t1, TRAP_CONTEXT_T1_OFFSET(t5)
    ld t2, TRAP_CONTEXT_T2_OFFSET(t5)
    ld s0, TRAP_CONTEXT_S0_OFFSET(t5)
    ld s1, TRAP_CONTEXT_S1_OFFSET(t5)
    ld a0, TRAP_CONTEXT_A0_OFFSET(t5)
    ld a1, TRAP_CONTEXT_A1_OFFSET(t5)
    ld a2, TRAP_CONTEXT_A2_OFFSET(t5)
    ld a3, TRAP_CONTEXT_A3_OFFSET(t5)
    ld a4, TRAP_CONTEXT_A4_OFFSET(t5)
    ld a5, TRAP_CONTEXT_A5_OFFSET(t5)
    ld a6, TRAP_CONTEXT_A6_OFFSET(t5)
    ld a7, TRAP_CONTEXT_A7_OFFSET(t5)
    ld s2, TRAP_CONTEXT_S2_OFFSET(t5)
    ld s3, TRAP_CONTEXT_S3_OFFSET(t5)
    ld s4, TRAP_CONTEXT_S4_OFFSET(t5)
    ld s5, TRAP_CONTEXT_S5_OFFSET(t5)
    ld s6, TRAP_CONTEXT_S6_OFFSET(t5)
    ld s7, TRAP_CONTEXT_S7_OFFSET(t5)
    ld s8, TRAP_CONTEXT_S8_OFFSET(t5)
    ld s9, TRAP_CONTEXT_S9_OFFSET(t5)
    ld s10, TRAP_CONTEXT_S10_OFFSET(t5)
    ld s11, TRAP_CONTEXT_S11_OFFSET(t5)
    ld t3, TRAP_CONTEXT_T3_OFFSET(t5)
    ld t4, TRAP_CONTEXT_T4_OFFSET(t5)
    ld t6, TRAP_CONTEXT_T6_OFFSET(t5)
    ld sp, TRAP_CONTEXT_SP_OFFSET(t5)
    ld t5, TRAP_CONTEXT_T5_OFFSET(t5)
    sret
.size riscv_enter_user, . - riscv_enter_user

.section .thread_kernel_stacks, "aw", @nobits
.balign 4096
.globl thread_kernel_stacks
thread_kernel_stacks:
    .skip 128 * 16 * 1024
.globl thread_kernel_stacks_end
thread_kernel_stacks_end:
