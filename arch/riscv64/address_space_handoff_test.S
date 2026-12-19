.section .text.address_space_handoff_payload, "ax", @progbits
.balign 4
.globl address_space_handoff_payload_start
address_space_handoff_payload_start:
.globl address_space_handoff_payload_ecall
address_space_handoff_payload_ecall:
    ecall
.globl address_space_handoff_payload_after_ecall
address_space_handoff_payload_after_ecall:
.globl address_space_handoff_payload_spin
address_space_handoff_payload_spin:
1:
    j 1b
.globl address_space_handoff_payload_end
address_space_handoff_payload_end:

.section .text, "ax", @progbits
.balign 4
.globl address_space_handoff_test_enter
.type address_space_handoff_test_enter, @function
address_space_handoff_test_enter:
    la t0, address_space_handoff_test_saved_state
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
    call address_space_handoff_test_enter_production
1:
    wfi
    j 1b
.size address_space_handoff_test_enter, . - address_space_handoff_test_enter

.globl address_space_handoff_test_supervisor_resume
.type address_space_handoff_test_supervisor_resume, @function
address_space_handoff_test_supervisor_resume:
    la t0, address_space_handoff_test_saved_state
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

    la t0, address_space_handoff_test_restored_state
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
.size address_space_handoff_test_supervisor_resume, . - address_space_handoff_test_supervisor_resume

.section .bss.address_space_handoff_test, "aw", @nobits
.balign 16
.globl address_space_handoff_test_saved_state
address_space_handoff_test_saved_state:
    .skip 136

.globl address_space_handoff_test_restored_state
address_space_handoff_test_restored_state:
    .skip 136
