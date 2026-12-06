.section .text, "ax", @progbits
.align 2
.globl micros_blk_service_test_report
.type micros_blk_service_test_report, @function

micros_blk_service_test_report:
    ebreak
1:
    j 1b
.size micros_blk_service_test_report, . - micros_blk_service_test_report
