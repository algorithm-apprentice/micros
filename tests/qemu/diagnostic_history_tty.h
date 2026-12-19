#ifndef MICROS_TESTS_QEMU_DIAGNOSTIC_HISTORY_TTY_H
#define MICROS_TESTS_QEMU_DIAGNOSTIC_HISTORY_TTY_H

struct micros_tty_diagnostic;

enum diagnostic_test_transfer_result {
    DIAGNOSTIC_TEST_TRANSFER_FAILED = 0,
    DIAGNOSTIC_TEST_TRANSFER_DEFERRED,
    DIAGNOSTIC_TEST_TRANSFER_COMPLETE,
};

enum diagnostic_test_transfer_result diagnostic_test_tty_transfer(
    struct micros_tty_diagnostic *diagnostic
);

#endif
