.section .text, "ax", @progbits
.align 2
.globl micros_mfs_service_test_report
.type micros_mfs_service_test_report, @function
micros_mfs_service_test_report:
    ebreak
1:
    j 1b
.size micros_mfs_service_test_report, . - micros_mfs_service_test_report
