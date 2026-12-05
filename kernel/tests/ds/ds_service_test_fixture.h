#ifndef MICROS_KERNEL_DS_SERVICE_TEST_FIXTURE_H
#define MICROS_KERNEL_DS_SERVICE_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "micros/ds.h"
#include "micros/tty.h"
#include "tests/qemu/ds_service_protocol.h"

extern const struct micros_bootstrap_manifest
    micros_ds_service_test_manifest;
extern const struct micros_bootstrap_image
    micros_ds_service_test_images[MICROS_DS_TEST_SERVICE_COUNT];
extern const uint64_t micros_ds_service_test_report_address;

#endif
