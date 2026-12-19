#ifndef BOOTSTRAP_MEMORY_H
#define BOOTSTRAP_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/fdt.h"
#include "micros/frame_allocator.h"

enum frame_allocator_error bootstrap_memory_initialize(
    const struct fdt_memory_map *memory_map
);

const struct frame_allocator *bootstrap_frame_allocator(void);

const struct memory_window_summary *bootstrap_memory_summary(void);

#ifdef MICROS_BUILD_FRAME_ALLOCATOR_TEST
bool bootstrap_memory_run_self_test(
    const struct fdt_memory_map *memory_map
);
#endif

#endif
