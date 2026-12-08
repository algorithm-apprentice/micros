    .section .text
    .option push
    .option norvc

    .globl micros_grant_ext_test_close_trusted
    .type micros_grant_ext_test_close_trusted, @function
micros_grant_ext_test_close_trusted:
    ebreak
    ret
    .size micros_grant_ext_test_close_trusted, . - micros_grant_ext_test_close_trusted

    .globl micros_grant_ext_test_report
    .type micros_grant_ext_test_report, @function
micros_grant_ext_test_report:
    ebreak
1:
    wfi
    j 1b
    .size micros_grant_ext_test_report, . - micros_grant_ext_test_report

    .option pop
