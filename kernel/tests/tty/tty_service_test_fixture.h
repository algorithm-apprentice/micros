#ifndef KERNEL_TTY_SERVICE_TEST_FIXTURE_H
#define KERNEL_TTY_SERVICE_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "micros/tty.h"
#include "tests/qemu/tty_handoff_protocol.h"

extern const struct micros_bootstrap_manifest
    tty_service_test_manifest;
extern const struct bootstrap_image
    tty_service_test_images[
        TTY_HANDOFF_TEST_SERVICE_COUNT
    ];
extern const uint64_t tty_service_test_report_address;

#endif
