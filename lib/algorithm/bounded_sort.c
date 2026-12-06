#include "micros/bounded_sort.h"

#include <stdint.h>

struct bounded_sort_range {
    uint8_t start;
    uint8_t count;
};

static uint8_t *element_at(uint8_t *base, size_t index, size_t width)
{
    return base + index * width;
}

static void swap_bytes(uint8_t *left, uint8_t *right, size_t byte_count)
{
    size_t index;

    if (left == right) {
        return;
    }
    for (index = 0; index < byte_count; ++index) {
        uint8_t saved = left[index];

        left[index] = right[index];
        right[index] = saved;
    }
}

static size_t median_of_three(
    uint8_t *base,
    size_t width,
    size_t a,
    size_t b,
    size_t c,
    micros_bounded_sort_compare compare,
    void *context
)
{
    uint8_t *pa = element_at(base, a, width);
    uint8_t *pb = element_at(base, b, width);
    uint8_t *pc = element_at(base, c, width);

    if (compare(pa, pb, context) < 0) {
        if (compare(pb, pc, context) < 0) {
            return b;
        }
        return compare(pa, pc, context) < 0 ? c : a;
    }
    if (compare(pb, pc, context) > 0) {
        return b;
    }
    return compare(pa, pc, context) > 0 ? c : a;
}

static void insertion_sort_range(
    uint8_t *base,
    size_t start,
    size_t count,
    size_t width,
    micros_bounded_sort_compare compare,
    void *context
)
{
    size_t i;

    for (i = 1; i < count; ++i) {
        size_t j = i;

        while (
            j > 0
            && compare(
                element_at(base, start + j - 1, width),
                element_at(base, start + j, width),
                context
            ) > 0
        ) {
            swap_bytes(
                element_at(base, start + j - 1, width),
                element_at(base, start + j, width),
                width
            );
            --j;
        }
    }
}

enum micros_bounded_sort_result micros_bounded_sort(
    void *base,
    size_t count,
    size_t width,
    micros_bounded_sort_compare compare,
    void *context
)
{
    /* Defer the larger partition so each nested active range at least halves. */
    struct bounded_sort_range pending[8];
    _Static_assert(MICROS_BOUNDED_SORT_COUNT_MAX <= 128, "recheck range stack and index bounds");
    size_t pending_count = 0;
    uint8_t *bytes = base;
    size_t start;
    size_t length;

    if (
        width == 0
        || compare == NULL
        || count > MICROS_BOUNDED_SORT_COUNT_MAX
        || (count != 0 && (base == NULL || width > SIZE_MAX / count))
    ) {
        return MICROS_BOUNDED_SORT_ERROR_ARGUMENT;
    }
    if (count < 2) {
        return MICROS_BOUNDED_SORT_OK;
    }

    start = 0;
    length = count;
    for (;;) {
        size_t mid;
        size_t pa;
        size_t pb;
        size_t pc;
        size_t pd;
        size_t left_count;
        size_t right_count;
        size_t swap_count;

        if (length < 7) {
            insertion_sort_range(
                bytes,
                start,
                length,
                width,
                compare,
                context
            );
            if (pending_count == 0) {
                break;
            }
            --pending_count;
            start = pending[pending_count].start;
            length = pending[pending_count].count;
            continue;
        }

        mid = start + length / 2;
        if (length > 7) {
            size_t lo = start;
            size_t hi = start + length - 1;

            if (length > 40) {
                size_t stride = length / 8;

                lo = median_of_three(
                    bytes,
                    width,
                    lo,
                    lo + stride,
                    lo + 2 * stride,
                    compare,
                    context
                );
                mid = median_of_three(
                    bytes,
                    width,
                    mid - stride,
                    mid,
                    mid + stride,
                    compare,
                    context
                );
                hi = median_of_three(
                    bytes,
                    width,
                    hi - 2 * stride,
                    hi - stride,
                    hi,
                    compare,
                    context
                );
            }
            mid = median_of_three(
                bytes,
                width,
                lo,
                mid,
                hi,
                compare,
                context
            );
        }

        swap_bytes(
            element_at(bytes, start, width),
            element_at(bytes, mid, width),
            width
        );

        pa = start + 1;
        pb = start + 1;
        pc = start + length - 1;
        pd = start + length - 1;
        for (;;) {
            while (pb <= pc) {
                int cmp = compare(
                    element_at(bytes, pb, width),
                    element_at(bytes, start, width),
                    context
                );

                if (cmp > 0) {
                    break;
                }
                if (cmp == 0) {
                    swap_bytes(
                        element_at(bytes, pa, width),
                        element_at(bytes, pb, width),
                        width
                    );
                    ++pa;
                }
                ++pb;
            }
            while (pb <= pc) {
                int cmp = compare(
                    element_at(bytes, pc, width),
                    element_at(bytes, start, width),
                    context
                );

                if (cmp < 0) {
                    break;
                }
                if (cmp == 0) {
                    swap_bytes(
                        element_at(bytes, pc, width),
                        element_at(bytes, pd, width),
                        width
                    );
                    --pd;
                }
                --pc;
            }
            if (pb > pc) {
                break;
            }
            swap_bytes(
                element_at(bytes, pb, width),
                element_at(bytes, pc, width),
                width
            );
            ++pb;
            --pc;
        }

        swap_count = (pa - start) < (pb - pa) ? (pa - start) : (pb - pa);
        if (swap_count > 0) {
            swap_bytes(
                element_at(bytes, start, width),
                element_at(bytes, pb - swap_count, width),
                swap_count * width
            );
        }

        {
            size_t end = start + length;

            swap_count = (pd - pc) < (end - 1 - pd)
                ? (pd - pc)
                : (end - 1 - pd);
            if (swap_count > 0) {
                swap_bytes(
                    element_at(bytes, pb, width),
                    element_at(bytes, end - swap_count, width),
                    swap_count * width
                );
            }
        }

        left_count = pb - pa;
        right_count = pd - pc;
        if (left_count > 1 && right_count > 1) {
            size_t right_start = start + length - right_count;

            if (left_count <= right_count) {
                pending[pending_count] = (struct bounded_sort_range){
                    .start = (uint8_t)right_start, .count = (uint8_t)right_count,
                };
                length = left_count;
            } else {
                pending[pending_count] = (struct bounded_sort_range){
                    .start = (uint8_t)start, .count = (uint8_t)left_count,
                };
                start = right_start;
                length = right_count;
            }
            ++pending_count;
        } else if (left_count > 1) {
            length = left_count;
        } else if (right_count > 1) {
            start = start + length - right_count;
            length = right_count;
        } else {
            if (pending_count == 0) {
                break;
            }
            --pending_count;
            start = pending[pending_count].start;
            length = pending[pending_count].count;
        }
    }
    return MICROS_BOUNDED_SORT_OK;
}
