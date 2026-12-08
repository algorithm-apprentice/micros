#ifndef MICROS_KERNEL_TESTS_IPC_IPC_ASYNC_TEST_IMAGE_H
#define MICROS_KERNEL_TESTS_IPC_IPC_ASYNC_TEST_IMAGE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"

extern const struct micros_bootstrap_image micros_ipc_async_probe_image;
extern const uint64_t micros_ipc_async_config_address;
extern const uint64_t micros_ipc_async_close_address;
extern const uint64_t micros_ipc_async_report_address;

#endif
