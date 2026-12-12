#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/scheduler/load_accounting.h"
#include "micros/kernel_objects.h"
#include "micros/scheduler_core.h"

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (false)

static struct micros_kernel_objects objects;

static bool setup_scheduler_objects(
    struct micros_hart_handle *hart_out,
    struct micros_thread_handle threads_out[4]
)
{
    struct micros_hart_handle hart;
    struct micros_process_handle proc;
    struct micros_user_context ctx = {0};

    memset(&objects, 0, sizeof(objects));
    EXPECT_TRUE(micros_kernel_objects_initialize(&objects, 1, 1) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(micros_hart_register(&objects, 0, &hart) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(
        micros_hart_install_trap_stacks(
            &objects, hart,
            0x80300000ULL, 0x80304000ULL,
            0x80308000ULL, 0x80309000ULL
        ) == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(micros_scheduler_accounting_initialize(&objects, hart, 1000) == MICROS_KERNEL_OBJECT_OK);
    for (size_t i = 0; i < 4; ++i) {
        uintptr_t sb = (uintptr_t)(0x80400000ULL + i * 0x8000ULL);
        uintptr_t st = sb + MICROS_THREAD_KERNEL_STACK_SIZE;

        EXPECT_TRUE(micros_process_create(&objects, &proc) == MICROS_KERNEL_OBJECT_OK);
        EXPECT_TRUE(micros_thread_create(&objects, proc, &threads_out[i]) == MICROS_KERNEL_OBJECT_OK);
        EXPECT_TRUE(
            micros_thread_attach_execution_context(&objects, threads_out[i], sb, st, &ctx)
                == MICROS_KERNEL_OBJECT_OK
        );
        EXPECT_TRUE(
            micros_thread_scheduler_admit(
                &objects, hart, threads_out[i], 7, 100000, true
            ) == MICROS_KERNEL_OBJECT_OK
        );
    }
    *hart_out = hart;
    return true;
}

static bool test_ready_count_and_freshness(void)
{
    struct micros_hart_handle hart;
    struct micros_thread_handle threads[4];
    struct micros_load_accounting_state load;
    struct micros_load_info info;

    EXPECT_TRUE(setup_scheduler_objects(&hart, threads));
    EXPECT_TRUE(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(objects.harts[hart.slot].ready_count == 4);
    EXPECT_TRUE(micros_load_accounting_count_runnable(&objects) == 4);

    /* Block 2 threads -> O(1) ready_count immediately drops to 2 and validates cleanly! */
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(&objects, threads[2], MICROS_THREAD_RTS_NO_QUANTUM)
            == MICROS_KERNEL_OBJECT_OK
        && micros_thread_runtime_flags_set(&objects, threads[3], MICROS_THREAD_RTS_PAGEFAULT)
            == MICROS_KERNEL_OBJECT_OK
        && micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK
        && objects.harts[hart.slot].ready_count == 2
    );

    /* Snapshot query freshness: instantaneous current_runnable reflects 2 even before any sample! */
    micros_load_accounting_initialize(&load, 10000, MICROS_LOAD_SAMPLE_INTERVAL_TICKS);
    EXPECT_TRUE(
        micros_load_accounting_snapshot(&load, &objects, 20000, &info)
        && info.version == MICROS_LOAD_INFO_VERSION
        && info.size == MICROS_LOAD_INFO_SIZE
        && info.fixed_scale == MICROS_LOAD_FIXED_SCALE
        && info.history_capacity == MICROS_LOAD_HISTORY_SLOTS
        && info.current_runnable == 2
        && info.sample_count == 0
        && info.live_processes == 4
        && info.live_threads == 4
        && info.uptime_ns == 1000000ULL
        && info.total_frames == 0ULL
        && info.free_frames == 0ULL
        && offsetof(struct micros_load_info, total_frames) == 96U
        && offsetof(struct micros_load_info, free_frames) == 104U
    );

    /* Unblock 1 thread -> immediate freshness update to 3 */
    EXPECT_TRUE(
        micros_thread_runtime_flags_unset(&objects, threads[2], MICROS_THREAD_RTS_NO_QUANTUM)
            == MICROS_KERNEL_OBJECT_OK
        && micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK
        && micros_load_accounting_snapshot(&load, &objects, 30000, &info)
        && info.current_runnable == 3
    );

    /* Corrupt ready_count -> scheduler_validate must detect invariant error! */
    objects.harts[hart.slot].ready_count = 99;
    EXPECT_TRUE(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_ERROR_INVARIANT);
    objects.harts[hart.slot].ready_count = 3;
    EXPECT_TRUE(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);
    return true;
}

static bool test_history_rollover_and_ewma_convergence(void)
{
    struct micros_hart_handle hart;
    struct micros_thread_handle threads[4];
    struct micros_load_accounting_state load;
    struct micros_load_info info;
    const uint64_t interval = MICROS_LOAD_SAMPLE_INTERVAL_TICKS;

    EXPECT_TRUE(setup_scheduler_objects(&hart, threads));
    micros_load_accounting_initialize(&load, 0, interval);

    /* Sub-interval ticks must not emit samples. */
    micros_load_accounting_on_tick(&load, &objects, interval - 1);
    EXPECT_TRUE(load.sample_count == 0 && load.last_slot == 0);

    /* Record 150 distinct deterministic samples directly to verify exact 64-slot circular rollover. */
    for (uint32_t i = 0; i < 150; ++i) {
        micros_load_accounting_record_sample(&load, (i % 7U) + 1U, (uint64_t)(i + 1U) * interval);
    }
    EXPECT_TRUE(
        micros_load_accounting_snapshot(&load, &objects, 150ULL * interval, &info)
        && info.sample_count == 150
        && info.last_slot == (150U % MICROS_LOAD_HISTORY_SLOTS)
    );
    for (uint32_t offset = 0; offset < MICROS_LOAD_HISTORY_SLOTS; ++offset) {
        uint32_t sample_idx = 150U - MICROS_LOAD_HISTORY_SLOTS + offset;
        uint32_t slot = sample_idx % MICROS_LOAD_HISTORY_SLOTS;
        EXPECT_TRUE(info.history[slot] == (uint16_t)((sample_idx % 7U) + 1U));
    }

    /* Deterministic step response: 0 -> 4 runnable for 60s (600 samples at 100ms):
     * Expected 1m EWMA = 4 * (1 - e^-1) * 65536 = 165709 (allow +-1.5%).
     * Verify avg_1m > avg_5m > avg_15m > 0. */
    micros_load_accounting_initialize(&load, 0, interval);
    for (uint64_t s = 1; s <= 600; ++s) {
        micros_load_accounting_on_tick(&load, &objects, s * interval);
    }
    EXPECT_TRUE(
        micros_load_accounting_snapshot(&load, &objects, 600ULL * interval, &info)
        && info.sample_count == 600
        && info.avg_1m >= 163000U && info.avg_1m <= 168500U
        && info.avg_1m > info.avg_5m
        && info.avg_5m > info.avg_15m
        && info.avg_15m > 0U
    );

    /* Drop load to 0 runnable for 120s -> avg_1m decays well below avg_5m. */
    for (size_t i = 0; i < 4; ++i) {
        EXPECT_TRUE(
            micros_thread_runtime_flags_set(&objects, threads[i], MICROS_THREAD_RTS_NO_QUANTUM)
                == MICROS_KERNEL_OBJECT_OK
        );
    }
    EXPECT_TRUE(objects.harts[hart.slot].ready_count == 0);
    {
        uint32_t peak_1m = info.avg_1m;

        for (uint64_t s = 601; s <= 1800; ++s) {
            micros_load_accounting_on_tick(&load, &objects, s * interval);
        }
        EXPECT_TRUE(
            micros_load_accounting_snapshot(&load, &objects, 1800ULL * interval, &info)
            && info.current_runnable == 0
            && info.avg_1m < peak_1m / 4U
            && info.avg_1m < info.avg_5m
        );
    }

    /* Large multi-interval jump (e.g., 500 intervals idle sleep) is bounded to 64 steps cleanly. */
    {
        uint64_t before = load.sample_count;

        micros_load_accounting_on_tick(&load, &objects, 2300ULL * interval);
        EXPECT_TRUE(
            load.sample_count == before + MICROS_LOAD_HISTORY_SLOTS
            && load.last_sample_counter == 2300ULL * interval
        );
    }

    /* Q32.32 deadzone regression: steady runnable=1 converges to exact 65536 (1.00) on avg_15m,
     * and steady runnable=0 decays to exact 0 (0.00) with zero Q16.16 rounding stall! */
    micros_load_accounting_initialize(&load, 0, interval);
    for (uint64_t s = 1; s <= 120000; ++s) {
        micros_load_accounting_record_sample(&load, 1U, s * interval);
    }
    EXPECT_TRUE(
        micros_load_accounting_snapshot(&load, &objects, 120000ULL * interval, &info)
        && info.avg_1m == MICROS_LOAD_FIXED_SCALE
        && info.avg_5m == MICROS_LOAD_FIXED_SCALE
        && info.avg_15m == MICROS_LOAD_FIXED_SCALE
    );
    for (uint64_t s = 120001; s <= 240000; ++s) {
        micros_load_accounting_record_sample(&load, 0U, s * interval);
    }
    EXPECT_TRUE(
        micros_load_accounting_snapshot(&load, &objects, 240000ULL * interval, &info)
        && info.avg_1m == 0U
        && info.avg_5m == 0U
        && info.avg_15m == 0U
    );
    return true;
}

int main(void)
{
    if (!test_ready_count_and_freshness()) {
        return 1;
    }
    if (!test_history_rollover_and_ewma_convergence()) {
        return 1;
    }
    puts("Load accounting tests passed");
    return 0;
}
