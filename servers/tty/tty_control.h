#ifndef MICROS_SERVERS_TTY_CONTROL_H
#define MICROS_SERVERS_TTY_CONTROL_H

#include "micros/runtime.h"

micros_runtime_result_t micros_tty_control_commit(
    micros_endpoint_t self_endpoint
);

micros_runtime_result_t micros_tty_control_irq_complete(void);

uint64_t micros_tty_control_clock_read(void *context);

micros_runtime_result_t micros_tty_control_diagnostic_register(
    micros_endpoint_t self_endpoint,
    uint8_t *snapshot
);
micros_runtime_result_t micros_tty_control_diagnostic_read(uint32_t previous);

#endif
