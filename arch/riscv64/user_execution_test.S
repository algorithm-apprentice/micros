.section .text.user_execution_payload, "ax", @progbits
.balign 4
.globl user_execution_payload_start
user_execution_payload_start:
    addi sp, sp, -16
    sd s0, 0(sp)
    ld s0, 0(sp)
    addi sp, sp, 16
.globl user_execution_payload_kernel_fault
user_execution_payload_kernel_fault:
    ld t1, 0(t0)
.globl user_execution_payload_after_fault
user_execution_payload_after_fault:
    li a7, 1
.globl user_execution_payload_first_ecall
user_execution_payload_first_ecall:
    ecall
.globl user_execution_payload_resume
user_execution_payload_resume:
    addi a0, a0, 1
    li a7, 2
.globl user_execution_payload_second_ecall
user_execution_payload_second_ecall:
    ecall
1:
    wfi
    j 1b
.globl user_execution_payload_end
user_execution_payload_end:

.section .text, "ax", @progbits
.balign 4
.globl user_execution_test_enter
.type user_execution_test_enter, @function
user_execution_test_enter:
    la t0, user_execution_test_saved_state
    sd ra, 0(t0)
    sd sp, 8(t0)
    sd gp, 16(t0)
    sd tp, 24(t0)
    sd s0, 32(t0)
    sd s1, 40(t0)
    sd s2, 48(t0)
    sd s3, 56(t0)
    sd s4, 64(t0)
    sd s5, 72(t0)
    sd s6, 80(t0)
    sd s7, 88(t0)
    sd s8, 96(t0)
    sd s9, 104(t0)
    sd s10, 112(t0)
    sd s11, 120(t0)
    csrr t1, sstatus
    sd t1, 128(t0)
    call user_execution_test_enter_production
1:
    wfi
    j 1b
.size user_execution_test_enter, . - user_execution_test_enter

.globl user_execution_test_supervisor_resume
.type user_execution_test_supervisor_resume, @function
user_execution_test_supervisor_resume:
    csrr t1, sstatus
    la t0, user_execution_test_immediate_status
    sd t1, 0(t0)

    la t0, user_execution_test_saved_state
    ld ra, 0(t0)
    ld gp, 16(t0)
    ld tp, 24(t0)
    ld s0, 32(t0)
    ld s1, 40(t0)
    ld s2, 48(t0)
    ld s3, 56(t0)
    ld s4, 64(t0)
    ld s5, 72(t0)
    ld s6, 80(t0)
    ld s7, 88(t0)
    ld s8, 96(t0)
    ld s9, 104(t0)
    ld s10, 112(t0)
    ld s11, 120(t0)
    ld t1, 128(t0)
    csrw sstatus, t1
    ld sp, 8(t0)

    la t0, user_execution_test_restored_state
    sd ra, 0(t0)
    sd sp, 8(t0)
    sd gp, 16(t0)
    sd tp, 24(t0)
    sd s0, 32(t0)
    sd s1, 40(t0)
    sd s2, 48(t0)
    sd s3, 56(t0)
    sd s4, 64(t0)
    sd s5, 72(t0)
    sd s6, 80(t0)
    sd s7, 88(t0)
    sd s8, 96(t0)
    sd s9, 104(t0)
    sd s10, 112(t0)
    sd s11, 120(t0)
    csrr t1, sstatus
    sd t1, 128(t0)
    ret
.size user_execution_test_supervisor_resume, . - user_execution_test_supervisor_resume

.section .bss.user_execution_test, "aw", @nobits
.balign 16
.globl user_execution_test_saved_state
user_execution_test_saved_state:
    .skip 136

.globl user_execution_test_restored_state
user_execution_test_restored_state:
    .skip 136

.globl user_execution_test_immediate_status
user_execution_test_immediate_status:
    .skip 8
