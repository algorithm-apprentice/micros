.section .text.ipc_syscall_payload, "ax", @progbits
.balign 4
.globl ipc_syscall_test_payload_start
ipc_syscall_test_payload_start:
.globl ipc_syscall_test_payload_ecall
ipc_syscall_test_payload_ecall:
    ecall
.globl ipc_syscall_test_payload_after_ecall
ipc_syscall_test_payload_after_ecall:
    j ipc_syscall_test_payload_ecall
.globl ipc_syscall_test_payload_spin
ipc_syscall_test_payload_spin:
    j ipc_syscall_test_payload_spin
.globl ipc_syscall_test_payload_end
ipc_syscall_test_payload_end:

.section .text, "ax", @progbits
.balign 4
.globl ipc_syscall_test_supervisor_resume
.type ipc_syscall_test_supervisor_resume, @function
ipc_syscall_test_supervisor_resume:
    la t0, ipc_syscall_test_saved_gp
    ld gp, 0(t0)
    la t0, ipc_syscall_test_saved_tp
    ld tp, 0(t0)
    la t0, ipc_syscall_test_saved_sp
    ld sp, 0(t0)
    tail ipc_syscall_test_finish
.size ipc_syscall_test_supervisor_resume, . - ipc_syscall_test_supervisor_resume
