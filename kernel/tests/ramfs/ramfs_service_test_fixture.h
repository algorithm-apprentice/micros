#ifndef KERNEL_RAMFS_SERVICE_TEST_FIXTURE_H
#define KERNEL_RAMFS_SERVICE_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "micros/ramfs.h"
#include "micros/tty.h"
#include "tests/qemu/ramfs_service_protocol.h"

extern const struct micros_bootstrap_manifest
    ramfs_service_test_manifest;
extern const struct bootstrap_image
    ramfs_service_test_images[
        RAMFS_TEST_SERVICE_COUNT
    ];
extern const uint64_t ramfs_service_test_report_address;

#endif
