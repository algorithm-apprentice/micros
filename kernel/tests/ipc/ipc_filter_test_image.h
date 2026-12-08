#ifndef MICROS_KERNEL_TESTS_IPC_IPC_FILTER_TEST_IMAGE_H
#define MICROS_KERNEL_TESTS_IPC_IPC_FILTER_TEST_IMAGE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"

extern const struct micros_bootstrap_image micros_ipc_filter_probe_image;
extern const uint64_t micros_ipc_filter_config_address;
extern const uint64_t micros_ipc_filter_close_address;
extern const uint64_t micros_ipc_filter_report_address;

#endif
