    .section .text
    .option push
    .option norvc
    .balign 4
    .globl micros_ds_service_test_report
    .type micros_ds_service_test_report, @function
micros_ds_service_test_report:
    ebreak
    ret
    .size micros_ds_service_test_report, \
        . - micros_ds_service_test_report
    .option pop
