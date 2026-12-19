.section .text, "ax", @progbits
.balign 8
.globl mmu_text_probe
.type mmu_text_probe, @function
mmu_text_probe:
    ret
.size mmu_text_probe, . - mmu_text_probe

.balign 4
.globl mmu_store_test_trigger
.type mmu_store_test_trigger, @function
mmu_store_test_trigger:
    la t0, mmu_text_probe
    li t1, 0
.globl mmu_store_fault
mmu_store_fault:
    sd t1, 0(t0)
.globl mmu_store_resume
mmu_store_resume:
    ret
.size mmu_store_test_trigger, . - mmu_store_test_trigger

.globl mmu_execute_test_trigger
.type mmu_execute_test_trigger, @function
mmu_execute_test_trigger:
    addi sp, sp, -16
    sd ra, 0(sp)
    la t0, mmu_writable_probe
    jalr ra, 0(t0)
.globl mmu_execute_resume
mmu_execute_resume:
    ld ra, 0(sp)
    addi sp, sp, 16
    ret
.size mmu_execute_test_trigger, . - mmu_execute_test_trigger

.section .data.mmu_test, "aw", @progbits
.balign 4
.globl mmu_writable_probe
mmu_writable_probe:
    .4byte 0x00008067

.section .text, "ax", @progbits
.option push
.option norvc
.balign 4
.globl mmu_large_load_test_trigger
.type mmu_large_load_test_trigger, @function
mmu_large_load_test_trigger:
.globl mmu_large_load_fault
mmu_large_load_fault:
    ld a0, 0(a0)
.globl mmu_large_load_resume
mmu_large_load_resume:
    ret
.size mmu_large_load_test_trigger, . - mmu_large_load_test_trigger
.option pop
