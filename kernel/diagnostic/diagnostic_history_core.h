#ifndef KERNEL_DIAGNOSTIC_HISTORY_CORE_H
#define KERNEL_DIAGNOSTIC_HISTORY_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/diagnostic.h"

struct micros_diagnostic_history {
    uint8_t ring[DIAGNOSTIC_RING_CAPACITY];
    uint8_t tail[DIAGNOSTIC_TAIL_CAPACITY];
    uint32_t next;
    uint32_t size;
    uint32_t tail_position;
};

struct diagnostic_span {
    uint32_t next;
    uint32_t length;
    uint32_t first_start;
    uint32_t first_length;
};

bool diagnostic_history_valid(const struct micros_diagnostic_history *history);
bool diagnostic_append(struct micros_diagnostic_history *history, uint8_t byte);
bool diagnostic_span(
    const struct micros_diagnostic_history *history,
    uint32_t previous,
    struct diagnostic_span *span
);

#endif
