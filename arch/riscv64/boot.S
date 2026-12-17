.section .text.boot, "ax", @progbits
.globl _start
.type _start, @function
_start:
    /*
     * Standard 64-byte RISC-V Linux booti v0.2 Image header (ADR-0263):
     * Documentation/arch/riscv/boot-image-header.rst.
     * Keep code0 uncompressed (4 bytes) so all header offsets stay exact
     * under RV64IMAC.
     */
.option push
.option norvc
    j _start_entry                      /* 0x00: u32 code0 (jal x0, +64) */
.option pop
    .word 0                             /* 0x04: u32 code1 */
    .quad 0x200000                      /* 0x08: u64 text_offset (2 MiB) */
    .quad __kernel_end - __kernel_start /* 0x10: u64 image_size (incl. BSS/stacks) */
    .quad 0                             /* 0x18: u64 flags (little-endian) */
    .word 0x00000002                    /* 0x20: u32 version (0.2) */
    .word 0                             /* 0x24: u32 res1 */
    .quad 0                             /* 0x28: u64 res2 */
    .quad 0x0000005643534952            /* 0x30: u64 magic ("RISCV\0\0\0") */
    .word 0x05435352                    /* 0x38: u32 magic2 ("RSC\x05") */
    .word 0                             /* 0x3c: u32 res3 (PE/COFF offset) */
.if (. - _start) != 64
.error "RISC-V booti Image header must be exactly 64 bytes"
.endif

_start_entry:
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
