#ifndef KERNEL_INIT_SHELL_BOOTSTRAP_H
#define KERNEL_INIT_SHELL_BOOTSTRAP_H

#include "kernel/boot/bootstrap_runtime.h"
#include "micros/init_shell_bootstrap.h"

extern const struct bootstrap_image
    init_shell_boot_images[MICROS_INIT_SHELL_SERVICE_COUNT];
extern const struct micros_bootstrap_manifest init_shell_boot_manifest;
extern const struct bootstrap_runtime_config init_shell_boot_config;

#endif
