.option push
.option norelax
.option norvc

.section .text.setjmp, "ax", @progbits
.balign 4
.globl setjmp
.globl _setjmp
.type setjmp, @function
.type _setjmp, @function
setjmp:
_setjmp:
    sd ra,    0(a0)
    sd sp,    8(a0)
    sd s0,   16(a0)
    sd s1,   24(a0)
    sd s2,   32(a0)
    sd s3,   40(a0)
    sd s4,   48(a0)
    sd s5,   56(a0)
    sd s6,   64(a0)
    sd s7,   72(a0)
    sd s8,   80(a0)
    sd s9,   88(a0)
    sd s10,  96(a0)
    sd s11, 104(a0)
    sd zero, 112(a0)
    sd zero, 120(a0)
    li a0, 0
    ret
.size setjmp, . - setjmp
.size _setjmp, . - _setjmp

.section .text.longjmp, "ax", @progbits
.balign 4
.globl longjmp
.globl _longjmp
.type longjmp, @function
.type _longjmp, @function
longjmp:
_longjmp:
    ld ra,    0(a0)
    ld sp,    8(a0)
    ld s0,   16(a0)
    ld s1,   24(a0)
    ld s2,   32(a0)
    ld s3,   40(a0)
    ld s4,   48(a0)
    ld s5,   56(a0)
    ld s6,   64(a0)
    ld s7,   72(a0)
    ld s8,   80(a0)
    ld s9,   88(a0)
    ld s10,  96(a0)
    ld s11, 104(a0)
    seqz t0, a1
    add a0, a1, t0
    ret
.size longjmp, . - longjmp
.size _longjmp, . - _longjmp

.section .text.sigsetjmp, "ax", @progbits
.balign 4
.globl sigsetjmp
.type sigsetjmp, @function
sigsetjmp:
    sd ra,    0(a0)
    sd sp,    8(a0)
    sd s0,   16(a0)
    sd s1,   24(a0)
    sd s2,   32(a0)
    sd s3,   40(a0)
    sd s4,   48(a0)
    sd s5,   56(a0)
    sd s6,   64(a0)
    sd s7,   72(a0)
    sd s8,   80(a0)
    sd s9,   88(a0)
    sd s10,  96(a0)
    sd s11, 104(a0)
    beqz a1, 1f
    tail __micros_sigsetjmp_tail
1:
    sd zero, 112(a0)
    sd zero, 120(a0)
    li a0, 0
    ret
.size sigsetjmp, . - sigsetjmp

.option pop

.section .note.GNU-stack, "", @progbits
