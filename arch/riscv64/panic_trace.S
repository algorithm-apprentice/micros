.section .text, "ax", @progbits
.option push
.option norvc
.option norelax
.balign 4

.globl panic_trace_frame_pointer
.type panic_trace_frame_pointer, @function
panic_trace_frame_pointer:
    mv a0, s0
    ret
.size panic_trace_frame_pointer, . - panic_trace_frame_pointer

.globl panic_trace_load_word
.type panic_trace_load_word, @function
panic_trace_load_word:
    ld a0, 0(a0)
    ret
.size panic_trace_load_word, . - panic_trace_load_word
.option pop
