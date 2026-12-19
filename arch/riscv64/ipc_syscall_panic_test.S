.section .text.ipc_syscall_panic_payload, "ax", @progbits
.balign 4
.globl ipc_syscall_panic_payload_start
ipc_syscall_panic_payload_start:
    ecall
1:
    wfi
    j 1b
.globl ipc_syscall_panic_payload_end
ipc_syscall_panic_payload_end:
