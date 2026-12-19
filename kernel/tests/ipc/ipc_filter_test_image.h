#ifndef KERNEL_TESTS_IPC_IPC_FILTER_TEST_IMAGE_H
#define KERNEL_TESTS_IPC_IPC_FILTER_TEST_IMAGE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"

extern const struct bootstrap_image ipc_filter_probe_image;
extern const uint64_t ipc_filter_config_address;
extern const uint64_t ipc_filter_close_address;
extern const uint64_t ipc_filter_report_address;

#endif
