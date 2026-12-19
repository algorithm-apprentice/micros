#ifndef KERNEL_IRQ_RUNTIME_H
#define KERNEL_IRQ_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/irq/irq_core.h"

struct hart;
struct trap_frame;

void irq_runtime_initialize(void);

struct irq_router *irq_runtime_router(void);

const struct irq_ops *irq_runtime_ops(void);

bool irq_runtime_handles_source(uint32_t source);

bool irq_runtime_has_enabled_sources(void);

void irq_runtime_dispatch_external(
    struct hart *hart,
    struct trap_frame *frame
);

bool irq_runtime_detach_endpoint(endpoint_t endpoint);

void irq_runtime_panic_disable(void);

#endif
