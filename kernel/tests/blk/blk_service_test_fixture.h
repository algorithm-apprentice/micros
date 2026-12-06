#ifndef MICROS_KERNEL_TESTS_BLK_BLK_SERVICE_TEST_FIXTURE_H
#define MICROS_KERNEL_TESTS_BLK_BLK_SERVICE_TEST_FIXTURE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"
#include "micros/blk.h"
#include "micros/ds.h"
#include "tests/qemu/blk_service_protocol.h"

extern const struct micros_bootstrap_image
    micros_blk_service_test_images[MICROS_BLK_TEST_SERVICE_COUNT];
extern const struct micros_bootstrap_manifest
    micros_blk_service_test_manifest;
extern const uint64_t micros_blk_service_test_report_address;

#endif
