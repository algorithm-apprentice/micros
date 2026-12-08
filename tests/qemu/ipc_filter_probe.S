    .section .text
    .option push
    .option norvc

    .globl micros_ipc_filter_test_close_peer
    .type micros_ipc_filter_test_close_peer, @function
micros_ipc_filter_test_close_peer:
    ebreak
    ret
    .size micros_ipc_filter_test_close_peer, . - micros_ipc_filter_test_close_peer

    .globl micros_ipc_filter_test_report
    .type micros_ipc_filter_test_report, @function
micros_ipc_filter_test_report:
    ebreak
1:
    wfi
    j 1b
    .size micros_ipc_filter_test_report, . - micros_ipc_filter_test_report

    .option pop
