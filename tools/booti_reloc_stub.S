/*
 * Minimal S-mode U-Boot booti relocation test stub (ADR-0264).
 *
 * OpenSBI enters at 0x80200000 with a0 = hart_id, a1 = FDT physical address.
 * This stub simulates U-Boot booting an unmodified micros.Image on a board with
 * a non-0x80000000 DRAM base: it rewrites the FDT /memory reg tuple from
 * (OLD_MEM_BASE, OLD_MEM_SIZE) to (NEW_MEM_BASE, NEW_MEM_SIZE), verifies the
 * RISC-V booti v0.2 RSC\x05 magic at RELOC_TARGET_IMAGE_PA, and jumps to
 * RELOC_TARGET_IMAGE_PA preserving (a0, a1).
 */
.section .text.boot, "ax", @progbits
.globl _start
.type _start, @function
_start:
    /* Read big-endian FDT totalsize from offset 4 of FDT header (a1). */
    lbu t0, 4(a1)
    lbu t1, 5(a1)
    lbu t2, 6(a1)
    lbu t3, 7(a1)
    slli t0, t0, 24
    slli t1, t1, 16
    slli t2, t2, 8
    or t0, t0, t1
    or t0, t0, t2
    or t1, t0, t3               /* t1 = totalsize */

    li t2, 0x100000             /* cap at 1 MiB */
    bleu t1, t2, 1f
    mv t1, t2
1:
    li t2, 16
    bltu t1, t2, .Lfail
    add t2, a1, t1
    addi t2, t2, -16            /* t2 = last valid 16-byte scan start */
    mv t0, a1                   /* t0 = scan cursor */

    li s0, RELOC_OLD_BASE_W0
    slli s0, s0, 32
    srli s0, s0, 32
    li s1, RELOC_OLD_BASE_W1
    slli s1, s1, 32
    srli s1, s1, 32
    li s2, RELOC_OLD_SIZE_W0
    slli s2, s2, 32
    srli s2, s2, 32
    li s3, RELOC_OLD_SIZE_W1
    slli s3, s3, 32
    srli s3, s3, 32

.Lscan:
    bgtu t0, t2, .Lfail
    lwu t3, 0(t0)
    bne t3, s0, .Lnext
    lwu t3, 4(t0)
    bne t3, s1, .Lnext
    lwu t3, 8(t0)
    bne t3, s2, .Lnext
    lwu t3, 12(t0)
    bne t3, s3, .Lnext

    /* Patch /memory reg to (NEW_MEM_BASE, NEW_MEM_SIZE) in big-endian u32 cells. */
    li t3, RELOC_NEW_BASE_W0
    sw t3, 0(t0)
    li t3, RELOC_NEW_BASE_W1
    sw t3, 4(t0)
    li t3, RELOC_NEW_SIZE_W0
    sw t3, 8(t0)
    li t3, RELOC_NEW_SIZE_W1
    sw t3, 12(t0)
    j .Lpatched

.Lnext:
    addi t0, t0, 4
    j .Lscan

.Lpatched:
    li t4, RELOC_TARGET_IMAGE_PA
    lwu t5, 0x38(t4)
    li t6, 0x05435352           /* "RSC\x05" booti v0.2 magic2 */
    bne t5, t6, .Lfail
    fence rw, rw
    fence.i
    jr t4

.Lfail:
    /* SBI SRST system failure shutdown if FDT or booti header mismatch. */
    li a7, 0x53525354
    li a6, 0
    li a0, 0
    li a1, 1
    ecall
2:
    wfi
    j 2b
.size _start, . - _start
