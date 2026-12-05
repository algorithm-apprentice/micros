#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "micros/bounded_sort.h"

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

struct count_context {
    size_t comparisons;
};

static int compare_u32(
    const void *left,
    const void *right,
    void *context
)
{
    uint32_t a = *(const uint32_t *)left;
    uint32_t b = *(const uint32_t *)right;

    if (context != NULL) {
        ((struct count_context *)context)->comparisons += 1;
    }
    return a < b ? -1 : (a > b ? 1 : 0);
}

struct odd_record {
    uint8_t key;
    uint8_t tag[2];
};

static int compare_odd(
    const void *left,
    const void *right,
    void *context
)
{
    const struct odd_record *a = left;
    const struct odd_record *b = right;

    (void)context;
    return (int)a->key - (int)b->key;
}

static bool test_arguments(void)
{
    uint32_t values[2] = {2, 1};

    EXPECT_TRUE(
        micros_bounded_sort(NULL, 0, sizeof(uint32_t), compare_u32, NULL)
            == MICROS_BOUNDED_SORT_OK
    );
    EXPECT_TRUE(
        micros_bounded_sort(values, 1, sizeof(uint32_t), compare_u32, NULL)
            == MICROS_BOUNDED_SORT_OK
        && values[0] == 2
        && values[1] == 1
    );
    EXPECT_TRUE(
        micros_bounded_sort(NULL, 2, sizeof(uint32_t), compare_u32, NULL)
            == MICROS_BOUNDED_SORT_ERROR_ARGUMENT
    );
    EXPECT_TRUE(
        micros_bounded_sort(values, 2, 0, compare_u32, NULL)
            == MICROS_BOUNDED_SORT_ERROR_ARGUMENT
    );
    EXPECT_TRUE(
        micros_bounded_sort(values, 2, sizeof(uint32_t), NULL, NULL)
            == MICROS_BOUNDED_SORT_ERROR_ARGUMENT
    );
    EXPECT_TRUE(
        micros_bounded_sort(
            values,
            MICROS_BOUNDED_SORT_COUNT_MAX + 1,
            sizeof(uint32_t),
            compare_u32,
            NULL
        ) == MICROS_BOUNDED_SORT_ERROR_ARGUMENT
    );
    EXPECT_TRUE(
        micros_bounded_sort(values, 2, SIZE_MAX, compare_u32, NULL)
            == MICROS_BOUNDED_SORT_ERROR_ARGUMENT
    );
    return true;
}

static bool verify_sorted_u32(const uint32_t *values, size_t count)
{
    size_t index;

    for (index = 1; index < count; ++index) {
        if (values[index - 1] > values[index]) {
            return false;
        }
    }
    return true;
}

static bool test_orders_and_boundaries(void)
{
    static const size_t lengths[] = {2, 6, 7, 8, 15, 40, 41, 64};
    size_t l;

    for (l = 0; l < sizeof(lengths) / sizeof(lengths[0]); ++l) {
        size_t n = lengths[l];
        uint32_t values[MICROS_BOUNDED_SORT_COUNT_MAX];
        struct count_context ctx;
        size_t i;

        /* Already sorted */
        for (i = 0; i < n; ++i) {
            values[i] = (uint32_t)i;
        }
        ctx.comparisons = 0;
        EXPECT_TRUE(
            micros_bounded_sort(values, n, sizeof(uint32_t), compare_u32, &ctx)
                == MICROS_BOUNDED_SORT_OK
            && verify_sorted_u32(values, n)
        );
        for (i = 0; i < n; ++i) {
            EXPECT_TRUE(values[i] == (uint32_t)i);
        }

        /* Reverse sorted */
        for (i = 0; i < n; ++i) {
            values[i] = (uint32_t)(n - 1 - i);
        }
        ctx.comparisons = 0;
        EXPECT_TRUE(
            micros_bounded_sort(values, n, sizeof(uint32_t), compare_u32, &ctx)
                == MICROS_BOUNDED_SORT_OK
            && verify_sorted_u32(values, n)
        );
        for (i = 0; i < n; ++i) {
            EXPECT_TRUE(values[i] == (uint32_t)i);
        }

        /* All equal (three-way partition handles in linear work) */
        for (i = 0; i < n; ++i) {
            values[i] = 42;
        }
        ctx.comparisons = 0;
        EXPECT_TRUE(
            micros_bounded_sort(values, n, sizeof(uint32_t), compare_u32, &ctx)
                == MICROS_BOUNDED_SORT_OK
            && verify_sorted_u32(values, n)
            && ctx.comparisons <= n * 2 + 12
        );

        /* Pipe-organ + duplicates */
        for (i = 0; i < n; ++i) {
            values[i] = (uint32_t)((i * 37 + 13) % 7);
        }
        EXPECT_TRUE(
            micros_bounded_sort(values, n, sizeof(uint32_t), compare_u32, NULL)
                == MICROS_BOUNDED_SORT_OK
            && verify_sorted_u32(values, n)
        );
    }
    return true;
}

static bool test_seeded_permutations_and_odd_width(void)
{
    uint32_t state = UINT32_C(0x13579bdf);
    size_t trial;

    for (trial = 0; trial < 200; ++trial) {
        size_t n = (trial % MICROS_BOUNDED_SORT_COUNT_MAX) + 1;
        uint32_t values[MICROS_BOUNDED_SORT_COUNT_MAX];
        uint32_t sum_before = 0;
        uint32_t sum_after = 0;
        size_t i;

        for (i = 0; i < n; ++i) {
            state = state * UINT32_C(1664525) + UINT32_C(1013904223);
            values[i] = (state >> 16) % 31;
            sum_before += values[i];
        }
        EXPECT_TRUE(
            micros_bounded_sort(values, n, sizeof(uint32_t), compare_u32, NULL)
                == MICROS_BOUNDED_SORT_OK
            && verify_sorted_u32(values, n)
        );
        for (i = 0; i < n; ++i) {
            sum_after += values[i];
        }
        EXPECT_TRUE(sum_before == sum_after);
    }

    {
        struct odd_record items[12];
        size_t i;

        for (i = 0; i < 12; ++i) {
            items[i].key = (uint8_t)(20 - i);
            items[i].tag[0] = items[i].key;
            items[i].tag[1] = (uint8_t)(items[i].key ^ 0x5a);
        }
        EXPECT_TRUE(
            micros_bounded_sort(
                items,
                12,
                sizeof(struct odd_record),
                compare_odd,
                NULL
            ) == MICROS_BOUNDED_SORT_OK
        );
        for (i = 0; i < 12; ++i) {
            uint8_t expected = (uint8_t)(9 + i);

            EXPECT_TRUE(
                items[i].key == expected
                && items[i].tag[0] == expected
                && items[i].tag[1] == (uint8_t)(expected ^ 0x5a)
            );
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_arguments()
        || !test_orders_and_boundaries()
        || !test_seeded_permutations_and_odd_width()
    ) {
        return 1;
    }
    printf("bounded sort tests passed\n");
    return 0;
}
