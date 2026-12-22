.section .text, "ax", @progbits
.balign 4
.globl riscv_write_satp_raw
.type riscv_write_satp_raw, @function
riscv_write_satp_raw:
    sfence.vma x0, x0
    csrw satp, a0
    sfence.vma x0, x0
    csrr a0, satp
    ret
.size riscv_write_satp_raw, . - riscv_write_satp_raw

.balign 4
.globl riscv_read_satp
.type riscv_read_satp, @function
riscv_read_satp:
    csrr a0, satp
    ret
.size riscv_read_satp, . - riscv_read_satp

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

/*
 * Zicbom cache-block maintenance instructions (verified via llvm-mc -mattr=+zicbom):
 *   cbo.inval (a0) = 0x0005200f
 *   cbo.clean (a0) = 0x0015200f
 *   cbo.flush (a0) = 0x0025200f
 * Encoded as raw .word so target build remains locked to rv64imac_zicsr_zifencei (ADR-0259).
 */
.balign 4
.globl riscv_cbo_inval_line
.type riscv_cbo_inval_line, @function
riscv_cbo_inval_line:
    .word 0x0005200f
    ret
.size riscv_cbo_inval_line, . - riscv_cbo_inval_line

.balign 4
.globl riscv_cbo_clean_line
.type riscv_cbo_clean_line, @function
riscv_cbo_clean_line:
    .word 0x0015200f
    ret
.size riscv_cbo_clean_line, . - riscv_cbo_clean_line

.balign 4
.globl riscv_cbo_flush_line
.type riscv_cbo_flush_line, @function
riscv_cbo_flush_line:
    .word 0x0025200f
    ret
.size riscv_cbo_flush_line, . - riscv_cbo_flush_line

.balign 4
.globl riscv_cbo_fence
.type riscv_cbo_fence, @function
riscv_cbo_fence:
    fence rw, rw
    ret
.size riscv_cbo_fence, . - riscv_cbo_fence
