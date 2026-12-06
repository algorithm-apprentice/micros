    .section .text
    .option push
    .option norvc
    .balign 4
    .globl micros_rs_service_test_report
    .type micros_rs_service_test_report, @function
micros_rs_service_test_report:
    ebreak
    ret
    .size micros_rs_service_test_report, \
        . - micros_rs_service_test_report
    .option pop
