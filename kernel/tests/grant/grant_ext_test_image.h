#ifndef KERNEL_TESTS_GRANT_GRANT_EXT_TEST_IMAGE_H
#define KERNEL_TESTS_GRANT_GRANT_EXT_TEST_IMAGE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"

extern const struct bootstrap_image grant_ext_probe_image;
extern const uint64_t grant_ext_config_address;
extern const uint64_t grant_ext_close_address;
extern const uint64_t grant_ext_report_address;

#endif
