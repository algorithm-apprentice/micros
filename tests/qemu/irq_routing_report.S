    .section .text
    .globl micros_irq_routing_test_report
    .type micros_irq_routing_test_report, @function
micros_irq_routing_test_report:
    ebreak
1:
    wfi
    j 1b
    .size micros_irq_routing_test_report, . - micros_irq_routing_test_report
