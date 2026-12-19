.section .text, "ax", @progbits
.balign 4
.globl riscv_activate_sv39
.type riscv_activate_sv39, @function
riscv_activate_sv39:
    sfence.vma x0, x0
    srli a0, a0, 12
    li t0, 8
    slli t0, t0, 60
    or a0, a0, t0
    csrw satp, a0
    sfence.vma x0, x0
    csrr a0, satp
    ret
.size riscv_activate_sv39, . - riscv_activate_sv39

.balign 4
.globl riscv_local_sfence_vma
.type riscv_local_sfence_vma, @function
riscv_local_sfence_vma:
    fence rw, rw
    sfence.vma x0, x0
    ret
.size riscv_local_sfence_vma, . - riscv_local_sfence_vma

.balign 4
.globl riscv_local_sfence_vma_address
.type riscv_local_sfence_vma_address, @function
riscv_local_sfence_vma_address:
    fence rw, rw
    sfence.vma a0, x0
    ret
.size riscv_local_sfence_vma_address, . - riscv_local_sfence_vma_address
