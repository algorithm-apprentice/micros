    .section .text
    .align 2
    .globl pm_service_report
    .type pm_service_report, @function
pm_service_report:
    ebreak
1:
    j 1b
    .size pm_service_report, .-pm_service_report
