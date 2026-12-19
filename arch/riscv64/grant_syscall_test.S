.section .text.grant_syscall_payload, "ax", @progbits
.balign 4
.globl grant_syscall_payload_start
grant_syscall_payload_start:
.globl grant_syscall_payload_ecall
grant_syscall_payload_ecall:
    ecall
.globl grant_syscall_payload_after_ecall
grant_syscall_payload_after_ecall:
    j grant_syscall_payload_spin
.globl grant_syscall_payload_spin
grant_syscall_payload_spin:
    j grant_syscall_payload_spin
.globl grant_syscall_payload_end
grant_syscall_payload_end:

.section .text, "ax", @progbits
.balign 4
.globl grant_syscall_test_supervisor_resume
.type grant_syscall_test_supervisor_resume, @function
grant_syscall_test_supervisor_resume:
    la t0, grant_syscall_test_saved_gp
    ld gp, 0(t0)
    la t0, grant_syscall_test_saved_tp
    ld tp, 0(t0)
    la t0, grant_syscall_test_saved_sp
    ld sp, 0(t0)
    tail grant_syscall_test_finish
.size grant_syscall_test_supervisor_resume, . - grant_syscall_test_supervisor_resume
