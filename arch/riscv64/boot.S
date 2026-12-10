.section .text.boot, "ax", @progbits
.globl _start
.type _start, @function
_start:
    la sp, __boot_stack_top

    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:
    call kernel_main
3:
    wfi
    j 3b
.size _start, . - _start

.balign 4
.globl micros_secondary_hart_entry
.type micros_secondary_hart_entry, @function
micros_secondary_hart_entry:
    /* OpenSBI HSM entry: a0 = hart_id, a1 = opaque (struct micros_hart *). */
    csrci sstatus, 2
    mv s0, a0
    mv s1, a1
    ld sp, 0(s1)
    la t0, micros_smp_kernel_root_pa
    ld a0, 0(t0)
    call micros_riscv_activate_sv39
    mv a0, s0
    mv a1, s1
    call micros_smp_secondary_main
1:
    wfi
    j 1b
.size micros_secondary_hart_entry, . - micros_secondary_hart_entry

.section .stack, "aw", @nobits
.balign 16
.globl __boot_stack_bottom
__boot_stack_bottom:
    .skip 16 * 1024
.globl __boot_stack_top
__boot_stack_top:
