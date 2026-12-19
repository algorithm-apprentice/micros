#ifndef KERNEL_BOOTSTRAP_TEST_FIXTURE_H
#define KERNEL_BOOTSTRAP_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "tests/qemu/bootstrap_protocol.h"

extern const struct micros_bootstrap_manifest
    bootstrap_test_manifest;
extern const struct bootstrap_image
    bootstrap_test_images[
        BOOTSTRAP_TEST_SERVICE_COUNT
    ];
extern const uint64_t
    bootstrap_test_probe_report_address;

#endif
