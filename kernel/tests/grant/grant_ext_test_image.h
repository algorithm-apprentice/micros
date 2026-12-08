#ifndef MICROS_KERNEL_TESTS_GRANT_GRANT_EXT_TEST_IMAGE_H
#define MICROS_KERNEL_TESTS_GRANT_GRANT_EXT_TEST_IMAGE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"

extern const struct micros_bootstrap_image micros_grant_ext_probe_image;
extern const uint64_t micros_grant_ext_config_address;
extern const uint64_t micros_grant_ext_close_address;
extern const uint64_t micros_grant_ext_report_address;

#endif
