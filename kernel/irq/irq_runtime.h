#ifndef MICROS_KERNEL_IRQ_RUNTIME_H
#define MICROS_KERNEL_IRQ_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/irq/irq_core.h"

struct micros_hart;
struct micros_trap_frame;

void micros_irq_runtime_initialize(void);

struct micros_irq_router *micros_irq_runtime_router(void);

const struct micros_irq_ops *micros_irq_runtime_ops(void);

bool micros_irq_runtime_handles_source(uint32_t source);

bool micros_irq_runtime_has_enabled_sources(void);

void micros_irq_runtime_dispatch_external(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
);

bool micros_irq_runtime_detach_endpoint(micros_endpoint_t endpoint);

void micros_irq_runtime_panic_disable(void);

#endif
