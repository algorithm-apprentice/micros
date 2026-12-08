#ifndef MICROS_KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_FIXTURE_H
#define MICROS_KERNEL_TESTS_IRQ_IRQ_ROUTING_TEST_FIXTURE_H

#include <stdint.h>

#include "kernel/boot/bootstrap_image.h"
#include "micros/bootstrap.h"
#include "tests/qemu/irq_routing_protocol.h"

extern const struct micros_bootstrap_image
    micros_irq_routing_test_images[MICROS_IRQ_TEST_SERVICE_COUNT];
extern const struct micros_bootstrap_manifest
    micros_irq_routing_test_manifest;
extern const uint64_t micros_irq_routing_test_report_address;

#endif
