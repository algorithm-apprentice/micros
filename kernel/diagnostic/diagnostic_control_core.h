#ifndef KERNEL_DIAGNOSTIC_CONTROL_CORE_H
#define KERNEL_DIAGNOSTIC_CONTROL_CORE_H

#include "kernel/diagnostic/diagnostic_history_core.h"
#include "micros/endpoint.h"

struct diagnostic_reader {
    bool registered;
    struct micros_process_handle process;
    uint64_t virtual_base;
    uint64_t pages[3];
};

enum diagnostic_control_result {
    DIAGNOSTIC_CONTROL_OK = 0,
    DIAGNOSTIC_CONTROL_ARGUMENT,
    DIAGNOSTIC_CONTROL_STATE,
    DIAGNOSTIC_CONTROL_MEMORY_FAULT,
    DIAGNOSTIC_CONTROL_INVARIANT,
};

enum diagnostic_control_result diagnostic_register(
    struct diagnostic_reader *reader,
    struct micros_process_handle process,
    uint64_t virtual_base,
    uint64_t length
);
enum diagnostic_control_result diagnostic_prepare_read(
    const struct diagnostic_reader *reader,
    const struct diagnostic_history *history,
    uint32_t previous,
    struct diagnostic_span *span
);
void diagnostic_copy(
    const struct diagnostic_reader *reader,
    const struct diagnostic_history *history,
    const struct diagnostic_span *span
);
enum diagnostic_control_result diagnostic_read(
    const struct diagnostic_reader *reader,
    const struct diagnostic_history *history,
    uint32_t previous
);

#endif
