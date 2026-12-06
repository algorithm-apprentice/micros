#ifndef MICROS_BOUNDED_SORT_H
#define MICROS_BOUNDED_SORT_H

#include <stddef.h>

enum {
    MICROS_BOUNDED_SORT_COUNT_MAX = 128,
};

typedef int (*micros_bounded_sort_compare)(
    const void *left,
    const void *right,
    void *context
);

enum micros_bounded_sort_result {
    MICROS_BOUNDED_SORT_OK = 0,
    MICROS_BOUNDED_SORT_ERROR_ARGUMENT = 1,
};

enum micros_bounded_sort_result micros_bounded_sort(
    void *base,
    size_t count,
    size_t width,
    micros_bounded_sort_compare compare,
    void *context
);

#endif
