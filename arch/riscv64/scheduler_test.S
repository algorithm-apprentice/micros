.section .text.scheduler_payload, "ax", @progbits
.balign 4
.globl scheduler_payload_start
scheduler_payload_start:
    bnez s1, scheduler_payload_loop
.globl scheduler_payload_ecall
scheduler_payload_ecall:
    ecall
    li s1, 1
.globl scheduler_payload_loop
scheduler_payload_loop:
    amoadd.d zero, t1, (s0)
#ifdef MICROS_BUILD_SCHEDULER_INVALID_OUTGOING_TEST
    li sp, 1
#endif
    j scheduler_payload_loop
.globl scheduler_payload_end
scheduler_payload_end:

.section .text, "ax", @progbits
.balign 4
.globl scheduler_test_enter
.type scheduler_test_enter, @function
scheduler_test_enter:
    la t0, scheduler_test_saved_state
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
    call scheduler_test_start_production
1:
    wfi
    j 1b
.size scheduler_test_enter, . - scheduler_test_enter

.globl scheduler_test_supervisor_resume
.type scheduler_test_supervisor_resume, @function
scheduler_test_supervisor_resume:
    csrr t1, sstatus
    la t0, scheduler_test_immediate_status
    sd t1, 0(t0)
    la t0, scheduler_test_saved_state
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
    la t0, scheduler_test_restored_state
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
.size scheduler_test_supervisor_resume, . - scheduler_test_supervisor_resume

.section .bss.scheduler_test, "aw", @nobits
.balign 16
.globl scheduler_test_saved_state
scheduler_test_saved_state:
    .skip 136
.globl scheduler_test_restored_state
scheduler_test_restored_state:
    .skip 136
.globl scheduler_test_immediate_status
scheduler_test_immediate_status:
    .skip 8
