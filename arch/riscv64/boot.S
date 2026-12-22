.section .text.boot, "ax", @progbits
.globl _start
.type _start, @function
_start:
    /*
     * Standard 64-byte RISC-V Linux booti v0.2 Image header (ADR-0263 / ADR-0264):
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
    /*
     * Position-independent S-mode entry (ADR-0264):
     *   a0 = boot hart_id, a1 = FDT physical address, satp = Bare.
     * Under -mcmodel=medany -fno-pic, la expands to PC-relative auipc+addi,
     * yielding exact runtime physical addresses while executing at P.
     */
    csrci sstatus, 2
    mv s0, a0
    mv s1, a1
    la s2, _start                       /* s2 = runtime physical base P */

    /* Zero BSS at physical [P + bss_start_off, P + bss_end_off). */
    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:
    /* Record runtime physical base P and image size. */
    la t0, kernel_phys_base
    sd s2, 0(t0)

    la t0, __kernel_start
    la t1, __kernel_end
    sub s3, t1, t0                      /* s3 = kernel_size */

    /*
     * Build early bootstrap Sv48/Sv39 page tables in BSS (ADR-0264 / ADR-0275):
     *   - early_boot_l2:
     *     - VPN2 510 (0xffffffff80000000): 2 MiB RWX leaves -> [P, P + kernel_size)
     *     - VPN2 256..447 (0xffffffc000000000, 192 GiB): 1 GiB RW/NX physmap leaves
     *     - VPN2 [slot_start..slot_end]: temporary 1 GiB RWX identity trampoline for P
     *   - early_boot_l3 (used when hardware supports Sv48, satp.MODE=9):
     *     - VPN3 511 (0xffffff8000000000..0xffffffffffffffff) -> early_boot_l2
     *     - VPN3 0   (0x0000000000000000..0x0000007fffffffff) -> early_boot_l2 (temp identity)
     */
    la t4, early_boot_l2         /* t4 = physical PA of early L2 */
    la t5, early_boot_l1         /* t5 = physical PA of early L1 kernel table */

    /* Populate early L1 kernel image table (2 MiB leaves). */
    li t0, 0                            /* byte offset within kernel image */
    li t1, 0x200000                     /* 2 MiB step */
    mv t2, t5                           /* &early_l1[0] */
    li t6, 512                          /* max 512 entries (1 GiB) */
3:
    bgeu t0, s3, 4f
    beqz t6, 4f
    add a2, s2, t0                      /* pa = P + offset */
    srli a2, a2, 12
    slli a2, a2, 10
    ori a2, a2, 0xcf                    /* V|R|W|X|A|D */
    sd a2, 0(t2)
    add t0, t0, t1
    addi t2, t2, 8
    addi t6, t6, -1
    j 3b
4:
    /* Link early_l2[510] -> early_l1 (non-leaf table PTE). */
    srli a2, t5, 12
    slli a2, a2, 10
    ori a2, a2, 0x01                    /* V only */
    li t0, 4080                         /* 510 * 8 */
    add t0, t4, t0
    sd a2, 0(t0)

    /* Populate early_l2[256..447] with 192 GiB linear physmap (1 GiB RW/NX leaves). */
    li t0, 0
    li t1, 192
    li t2, 2048                         /* 256 * 8 */
    add t2, t4, t2
5:
    bgeu t0, t1, 6f
    slli a2, t0, 28                     /* PPN2 = i (bit 28 in Sv39 PTE) */
    ori a2, a2, 0xc7                    /* V|R|W|A|D (NX, U=0) */
    sd a2, 0(t2)
    addi t0, t0, 1
    addi t2, t2, 8
    j 5b
6:
    /* Install temporary 1 GiB identity RWX trampoline for [P, P + kernel_size). */
    srli s4, s2, 30                     /* s4 = slot_start */
    add t0, s2, s3
    addi t0, t0, -1
    srli s5, t0, 30                     /* s5 = slot_end */
    mv t0, s4
7:
    bgtu t0, s5, 8f
    slli a2, t0, 28
    ori a2, a2, 0xcf                    /* V|R|W|X|A|D */
    slli t1, t0, 3
    add t1, t4, t1
    sd a2, 0(t1)
    addi t0, t0, 1
    j 7b
8:
    /* Populate early_boot_l3[511] (higher half) and early_boot_l3[0] (temp identity) -> early_boot_l2. */
    la t3, early_boot_l3
    srli a2, t4, 12
    slli a2, a2, 10
    ori a2, a2, 0x01                    /* V only (table PTE) */
    li t0, 4088                         /* 511 * 8 */
    add t0, t3, t0
    sd a2, 0(t0)
    sd a2, 0(t3)                        /* slot 0: temporary identity trampoline */

    /*
     * WARL satp probe (ADR-0275): attempt Sv48 (MODE=9) with early_boot_l3 first.
     * On Sv39-only cores (e.g., sifive_u U54 or -cpu rv64,sv48=off), hardware ignores
     * the unsupported MODE=9 write so satp stays Bare and we fall back cleanly to Sv39.
     */
    fence rw, rw
    sfence.vma x0, x0
    srli t0, t3, 12
    li t1, 9
    slli t1, t1, 60
    or t0, t0, t1
    csrw satp, t0
    sfence.vma x0, x0
    csrr t2, satp
    srli t2, t2, 60
    li t1, 9
    beq t2, t1, .Lmmu_sv48_active

    /* Fallback to 3-level Sv39 (MODE=8) with early_boot_l2. */
    srli t0, t4, 12
    li t1, 8
    slli t1, t1, 60
    or t0, t0, t1
    csrw satp, t0
    sfence.vma x0, x0
    la t0, early_boot_root_pa
    sd t4, 0(t0)
    li t1, 8
    la t0, riscv_mmu_mode_active
    sd t1, 0(t0)
    j .Lmmu_jump_high

.Lmmu_sv48_active:
    la t0, early_boot_root_pa
    sd t3, 0(t0)
    li t1, 9
    la t0, riscv_mmu_mode_active
    sd t1, 0(t0)

.Lmmu_jump_high:
    la t0, _start_high                  /* physical address P + offset */
    sub t0, t0, s2                      /* exact offset from _start */
    li t1, -1
    slli t1, t1, 31                     /* 0xffffffff80000000 */
    add t0, t0, t1                      /* higher-half VA of _start_high */
    jr t0

_start_high:
    /* Immediately remove temporary lower-half identity mappings in both L2 and L3. */
    la t4, early_boot_l2                /* higher-half VA */
    mv t0, s4
9:
    bgtu t0, s5, 10f
    slli t1, t0, 3
    add t1, t4, t1
    sd zero, 0(t1)
    addi t0, t0, 1
    j 9b
10:
    la t3, early_boot_l3
    sd zero, 0(t3)
    fence rw, rw
    sfence.vma x0, x0

    la sp, __boot_stack_top
    mv a0, s0
    mv a1, s1
    call kernel_main
11:
    wfi
    j 11b
.size _start, . - _start

.balign 4
.globl early_boot_identity_enable
.type early_boot_identity_enable, @function
early_boot_identity_enable:
    la t4, early_boot_l2
    la t0, kernel_phys_base
    ld t1, 0(t0)                        /* P */
    la t2, __kernel_start
    la t3, __kernel_end
    sub t2, t3, t2                      /* kernel_size */
    srli t0, t1, 30                     /* slot_start */
    add t3, t1, t2
    addi t3, t3, -1
    srli t3, t3, 30                     /* slot_end */
1:
    bgtu t0, t3, 2f
    slli t5, t0, 28
    ori t5, t5, 0xcf                    /* V|R|W|X|A|D */
    slli t6, t0, 3
    add t6, t4, t6
    sd t5, 0(t6)
    addi t0, t0, 1
    j 1b
2:
    la t2, early_boot_l3
    li t6, 4088                         /* 511 * 8 */
    add t6, t2, t6
    ld t5, 0(t6)                        /* copy L3[511] (table PTE -> early_boot_l2) */
    sd t5, 0(t2)                        /* into L3[0] for Sv48 identity trampoline */
    fence rw, rw
    ret
.size early_boot_identity_enable, . - early_boot_identity_enable

.balign 4
.globl early_boot_identity_disable
.type early_boot_identity_disable, @function
early_boot_identity_disable:
    la t4, early_boot_l2
    la t0, kernel_phys_base
    ld t1, 0(t0)
    la t2, __kernel_start
    la t3, __kernel_end
    sub t2, t3, t2
    srli t0, t1, 30
    add t3, t1, t2
    addi t3, t3, -1
    srli t3, t3, 30
1:
    bgtu t0, t3, 2f
    slli t6, t0, 3
    add t6, t4, t6
    sd zero, 0(t6)
    addi t0, t0, 1
    j 1b
2:
    la t2, early_boot_l3
    sd zero, 0(t2)
    fence rw, rw
    sfence.vma x0, x0
    ret
.size early_boot_identity_disable, . - early_boot_identity_disable

.balign 4
.globl secondary_hart_entry
.type secondary_hart_entry, @function
secondary_hart_entry:
    /*
     * OpenSBI HSM entry (satp = Bare, PC = physical P + offset):
     *   a0 = hart_id, a1 = higher-half struct hart *.
     * Pivot through early_boot_root_pa using riscv_mmu_mode_active (Sv48 or Sv39)
     * to higher half without using a stack, then switch to final W^X smp_kernel_root_pa.
     */
    csrci sstatus, 2
    mv s0, a0
    mv s1, a1
    la s2, _start

    la t0, early_boot_root_pa
    ld t0, 0(t0)
    la t1, riscv_mmu_mode_active
    ld t1, 0(t1)
    sfence.vma x0, x0
    srli t0, t0, 12
    slli t1, t1, 60
    or t0, t0, t1
    csrw satp, t0
    sfence.vma x0, x0

    la t0, .Lsecondary_high
    sub t0, t0, s2
    li t1, -1
    slli t1, t1, 31                     /* 0xffffffff80000000 */
    add t0, t0, t1
    jr t0

.Lsecondary_high:
    ld sp, 0(s1)
    la t0, smp_kernel_root_pa
    ld a0, 0(t0)
    call riscv_activate_mmu
    mv a0, s0
    mv a1, s1
    call smp_secondary_main
1:
    wfi
    j 1b
.size secondary_hart_entry, . - secondary_hart_entry

.section .bss, "aw", @nobits
.balign 4096
.globl early_boot_l3
early_boot_l3:
    .skip 4096
.balign 4096
.globl early_boot_l2
early_boot_l2:
    .skip 4096
.balign 4096
.globl early_boot_l1
early_boot_l1:
    .skip 4096
.balign 8
.globl riscv_mmu_mode_active
riscv_mmu_mode_active:
    .skip 8

.section .stack, "aw", @nobits
.balign 16
.globl __boot_stack_bottom
__boot_stack_bottom:
    .skip 16 * 1024
.globl __boot_stack_top
__boot_stack_top:
