    .section .text
    .option push
    .option norvc

    .globl micros_ipc_async_test_close_ephemeral
    .type micros_ipc_async_test_close_ephemeral, @function
micros_ipc_async_test_close_ephemeral:
    ebreak
    ret
    .size micros_ipc_async_test_close_ephemeral, . - micros_ipc_async_test_close_ephemeral

    .globl micros_ipc_async_test_report
    .type micros_ipc_async_test_report, @function
micros_ipc_async_test_report:
    ebreak
1:
    wfi
    j 1b
    .size micros_ipc_async_test_report, . - micros_ipc_async_test_report

    .option pop
