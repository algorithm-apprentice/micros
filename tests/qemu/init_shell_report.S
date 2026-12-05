    .section .text.init_shell_report, "ax", @progbits
    .balign 4
    .globl micros_init_shell_report
    .type micros_init_shell_report, @function
    .option push
    .option norelax
    .option norvc
micros_init_shell_report:
    ebreak
    ret
    .size micros_init_shell_report, . - micros_init_shell_report
    .option pop
    .section .note.GNU-stack, "", @progbits
