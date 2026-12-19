#ifndef KERNEL_VM_HANDOFF_TEST_FIXTURE_H
#define KERNEL_VM_HANDOFF_TEST_FIXTURE_H

#include "kernel/boot/bootstrap_image.h"
#include "tests/qemu/vm_handoff_protocol.h"

extern const struct micros_bootstrap_manifest
    vm_handoff_test_manifest;
extern const struct bootstrap_image
    vm_handoff_test_images[
        VM_HANDOFF_TEST_SERVICE_COUNT
    ];
extern const uint64_t vm_handoff_test_report_address;

#endif
