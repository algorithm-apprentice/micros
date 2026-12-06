    .section .text
    .option push
    .option norvc
    .balign 4
    .globl micros_sched_service_test_report
    .type micros_sched_service_test_report, @function
micros_sched_service_test_report:
    ebreak
    ret
    .size micros_sched_service_test_report, \
        . - micros_sched_service_test_report
    .option pop
