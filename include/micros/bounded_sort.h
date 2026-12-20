#ifndef BOUNDED_SORT_H
#define BOUNDED_SORT_H

#include <stddef.h>

enum {
    BOUNDED_SORT_COUNT_MAX = 128,
};

typedef int (*bounded_sort_compare)(
    const void *left,
    const void *right,
    void *context
);

enum bounded_sort_result {
    BOUNDED_SORT_OK = 0,
    BOUNDED_SORT_ERROR_ARGUMENT = 1,
};

enum bounded_sort_result bounded_sort(
    void *base,
    size_t count,
    size_t width,
    bounded_sort_compare compare,
    void *context
);

#endif
