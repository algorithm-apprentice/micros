.option push
.option norelax
.option norvc

.section .text.plibc_pthread_ctx_switch, "ax", @progbits
.balign 4
.globl plibc_pthread_ctx_switch
.type plibc_pthread_ctx_switch, @function
plibc_pthread_ctx_switch:
    sd ra,   0(a0)
    sd sp,   8(a0)
    sd s0,  16(a0)
    sd s1,  24(a0)
    sd s2,  32(a0)
    sd s3,  40(a0)
    sd s4,  48(a0)
    sd s5,  56(a0)
    sd s6,  64(a0)
    sd s7,  72(a0)
    sd s8,  80(a0)
    sd s9,  88(a0)
    sd s10, 96(a0)
    sd s11, 104(a0)

    ld ra,   0(a1)
    ld sp,   8(a1)
    ld s0,  16(a1)
    ld s1,  24(a1)
    ld s2,  32(a1)
    ld s3,  40(a1)
    ld s4,  48(a1)
    ld s5,  56(a1)
    ld s6,  64(a1)
    ld s7,  72(a1)
    ld s8,  80(a1)
    ld s9,  88(a1)
    ld s10, 96(a1)
    ld s11, 104(a1)
    ret
.size plibc_pthread_ctx_switch, . - plibc_pthread_ctx_switch

.section .text.plibc_pivot_stack, "ax", @progbits
.balign 4
.globl plibc_pivot_stack
.type plibc_pivot_stack, @function
plibc_pivot_stack:
    mv sp, a2
    jr a3
.size plibc_pivot_stack, . - plibc_pivot_stack

.section .text.plibc_call_on_stack, "ax", @progbits
.balign 4
.globl plibc_call_on_stack
.type plibc_call_on_stack, @function
plibc_call_on_stack:
    addi a0, a0, -16
    sd ra, 8(a0)
    sd sp, 0(a0)
    mv sp, a0
    mv a0, a2
    jalr ra, a1, 0
    ld ra, 8(sp)
    ld sp, 0(sp)
    ret
.size plibc_call_on_stack, . - plibc_call_on_stack
.option pop

.section .note.GNU-stack, "", @progbits
