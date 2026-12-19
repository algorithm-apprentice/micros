#ifndef KERNEL_PM_SERVICE_TEST_FIXTURE_H
#define KERNEL_PM_SERVICE_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "tests/qemu/pm_service_protocol.h"

extern const struct micros_bootstrap_manifest
    pm_service_test_manifest;
extern const struct bootstrap_image
    pm_service_test_images[PM_TEST_SERVICE_COUNT];
extern const uint64_t pm_service_test_report_address;

#endif
