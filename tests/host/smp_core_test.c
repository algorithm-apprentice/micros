#include "kernel/smp/smp_core.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "micros/fdt.h"
#include "micros/kernel_objects.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            return 1;                                                             \
        }                                                                         \
    } while (0)

struct lock_stress_ctx {
    struct micros_ticket_lock lock;
    uint64_t counter;
    uint64_t per_thread_iters;
};

static void *lock_stress_worker(void *arg)
{
    struct lock_stress_ctx *ctx = (struct lock_stress_ctx *)arg;

    for (uint64_t i = 0; i < ctx->per_thread_iters; ++i) {
        micros_ticket_lock_acquire(&ctx->lock);
        ctx->counter += 1ULL;
        micros_ticket_lock_release(&ctx->lock);
    }
    return NULL;
}

static int test_ticket_lock_stress(void)
{
    struct lock_stress_ctx ctx;
    pthread_t tids[4];

    micros_ticket_lock_init(&ctx.lock);
    ctx.counter = 0;
    ctx.per_thread_iters = 50000ULL;

    CHECK(!micros_ticket_lock_is_locked(&ctx.lock));
    CHECK(micros_ticket_lock_try_acquire(&ctx.lock));
    CHECK(micros_ticket_lock_is_locked(&ctx.lock));
    CHECK(!micros_ticket_lock_try_acquire(&ctx.lock));
    micros_ticket_lock_release(&ctx.lock);
    CHECK(!micros_ticket_lock_is_locked(&ctx.lock));

    for (size_t i = 0; i < 4U; ++i) {
        CHECK(pthread_create(&tids[i], NULL, lock_stress_worker, &ctx) == 0);
    }
    for (size_t i = 0; i < 4U; ++i) {
        CHECK(pthread_join(tids[i], NULL) == 0);
    }
    CHECK(ctx.counter == 200000ULL);
    CHECK(!micros_ticket_lock_is_locked(&ctx.lock));
    return 0;
}

static int test_other_harts_mask(void)
{
    CHECK(micros_smp_other_harts_mask(0x0fULL, 0U) == 0x0eULL);
    CHECK(micros_smp_other_harts_mask(0x0fULL, 2U) == 0x0bULL);
    CHECK(micros_smp_other_harts_mask(0x01ULL, 0U) == 0x00ULL);
    CHECK(micros_smp_other_harts_mask(0x0fULL, 64U) == 0x0fULL);
    return 0;
}

static int test_work_stealing_and_idle_selection(void)
{
    static struct micros_kernel_objects objects;
    struct micros_hart_handle harts[4];
    struct micros_process_handle procs[3];
    struct micros_thread_handle threads[3];
    struct micros_user_context uctx;
    struct micros_thread_handle stolen = {0, 0};
    size_t idle_slot = 99U;
    uint64_t online_mask = 0x0fULL;

    memset(&objects, 0, sizeof(objects));
    memset(&uctx, 0, sizeof(uctx));
    uctx.sepc = UINT64_C(0x40000000);
    uctx.sp = UINT64_C(0x7fffff00);

    CHECK(micros_kernel_objects_initialize(&objects, 1U, 4U) == MICROS_KERNEL_OBJECT_OK);
    for (size_t i = 0; i < 4U; ++i) {
        uintptr_t pbot = UINT64_C(0x80300000) + (uintptr_t)i * 0x10000U;
        uintptr_t ebot = pbot + 0x5000U;

        CHECK(micros_hart_register(&objects, i, &harts[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(
            micros_hart_install_trap_stacks(
                &objects,
                harts[i],
                pbot,
                pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE,
                ebot,
                ebot + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        CHECK(
            micros_scheduler_accounting_initialize(&objects, harts[i], 1000ULL)
                == MICROS_KERNEL_OBJECT_OK
        );
    }

    /* Admit 3 runnable threads all initially on hart 0 (priorities 7, 3, 5). */
    {
        static const uint8_t prios[3] = {7U, 3U, 5U};

        for (size_t i = 0; i < 3U; ++i) {
            uintptr_t kbot = UINT64_C(0x80400000) + (uintptr_t)i * 0x8000U;

            CHECK(micros_process_create(&objects, &procs[i]) == MICROS_KERNEL_OBJECT_OK);
            CHECK(
                micros_thread_create(&objects, procs[i], &threads[i])
                    == MICROS_KERNEL_OBJECT_OK
            );
            CHECK(
                micros_thread_attach_execution_context(
                    &objects,
                    threads[i],
                    kbot,
                    kbot + MICROS_THREAD_KERNEL_STACK_SIZE,
                    &uctx
                ) == MICROS_KERNEL_OBJECT_OK
            );
            CHECK(
                micros_thread_scheduler_admit(&objects, harts[0], threads[i], prios[i], 10000ULL, true)
                    == MICROS_KERNEL_OBJECT_OK
            );
        }
    }

    /* Simulate hart 0 currently running highest-priority thread[1] (prio 3). */
    objects.harts[0].current_thread = threads[1];
    objects.harts[0].trap.primary_stack_bottom = objects.threads[threads[1].slot].kernel_stack_bottom;
    objects.harts[0].trap.primary_stack_top = objects.threads[threads[1].slot].kernel_stack_top;
    objects.harts[0].accounting_owner = MICROS_SCHEDULER_ACCOUNTING_THREAD;
    objects.harts[0].accounted_thread = threads[1];
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Idle selection skips hart 0 (busy) and selects hart 1. */
    CHECK(micros_smp_select_idle_hart(&objects, online_mask, 0U, &idle_slot) && idle_slot == 1U);

    /* Hart 1 steals highest-priority non-running thread -> thread[2] (prio 5), NOT thread[1] (running)! */
    CHECK(micros_smp_steal_runnable_thread(&objects, online_mask, harts[1], &stolen));
    CHECK(stolen.slot == threads[2].slot && stolen.generation == threads[2].generation);
    CHECK(objects.harts[0].ready_count == 2U && objects.harts[1].ready_count == 1U);
    CHECK(objects.threads[stolen.slot].scheduler_hart.slot == 1U);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Hart 2 steals remaining non-running thread -> thread[0] (prio 7). */
    CHECK(micros_smp_steal_runnable_thread(&objects, online_mask, harts[2], &stolen));
    CHECK(stolen.slot == threads[0].slot && stolen.generation == threads[0].generation);
    CHECK(objects.harts[0].ready_count == 1U && objects.harts[2].ready_count == 1U);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Mark hart 1 and hart 2 as running their threads too -> hart 3 has nothing left to steal! */
    objects.harts[1].current_thread = threads[2];
    objects.harts[1].trap.primary_stack_bottom = objects.threads[threads[2].slot].kernel_stack_bottom;
    objects.harts[1].trap.primary_stack_top = objects.threads[threads[2].slot].kernel_stack_top;
    objects.harts[1].accounting_owner = MICROS_SCHEDULER_ACCOUNTING_THREAD;
    objects.harts[1].accounted_thread = threads[2];

    objects.harts[2].current_thread = threads[0];
    objects.harts[2].trap.primary_stack_bottom = objects.threads[threads[0].slot].kernel_stack_bottom;
    objects.harts[2].trap.primary_stack_top = objects.threads[threads[0].slot].kernel_stack_top;
    objects.harts[2].accounting_owner = MICROS_SCHEDULER_ACCOUNTING_THREAD;
    objects.harts[2].accounted_thread = threads[0];

    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);
    CHECK(!micros_smp_steal_runnable_thread(&objects, online_mask, harts[3], &stolen));
    CHECK(micros_smp_select_idle_hart(&objects, online_mask, 0U, &idle_slot) && idle_slot == 3U);
    return 0;
}

static void fdt_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xffU);
    p[1] = (uint8_t)((v >> 16) & 0xffU);
    p[2] = (uint8_t)((v >> 8) & 0xffU);
    p[3] = (uint8_t)(v & 0xffU);
}

static size_t fdt_push_u32(uint8_t *buf, size_t pos, uint32_t v)
{
    fdt_put_be32(buf + pos, v);
    return pos + 4U;
}

static size_t fdt_push_node(uint8_t *buf, size_t pos, const char *name)
{
    size_t n = strlen(name) + 1U;

    pos = fdt_push_u32(buf, pos, 1U);
    memcpy(buf + pos, name, n);
    pos += n;
    while ((pos & 3U) != 0U) {
        buf[pos++] = 0;
    }
    return pos;
}

static size_t fdt_push_prop(
    uint8_t *buf,
    size_t pos,
    uint32_t nameoff,
    const void *val,
    uint32_t len
)
{
    pos = fdt_push_u32(buf, pos, 3U);
    pos = fdt_push_u32(buf, pos, len);
    pos = fdt_push_u32(buf, pos, nameoff);
    if (len > 0U) {
        memcpy(buf + pos, val, len);
        pos += len;
    }
    while ((pos & 3U) != 0U) {
        buf[pos++] = 0;
    }
    return pos;
}

static int test_fdt_cpus_discovery(void)
{
    _Alignas(8) uint8_t blob[1024];
    static const char strings[] = "#address-cells\0#size-cells\0device_type\0reg\0status\0";
    /* Offsets in strings[]: */
    const uint32_t off_ac = 0U;
    const uint32_t off_sc = 15U;
    const uint32_t off_dt = 27U;
    const uint32_t off_reg = 39U;
    const uint32_t off_st = 43U;
    uint8_t u32_1[4] = {0, 0, 0, 1};
    uint8_t u32_2[4] = {0, 0, 0, 2};
    uint8_t mem_reg[16] = {0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0, 0, 0x08, 0, 0, 0};
    uint8_t cpu_reg[4] = {0, 0, 0, 0};
    size_t rsv_off = 48U;
    size_t st_off = rsv_off + 16U;
    size_t pos = st_off;
    size_t str_off;
    struct micros_fdt_memory_map map;

    memset(blob, 0, sizeof(blob));
    pos = fdt_push_node(blob, pos, "");
    pos = fdt_push_prop(blob, pos, off_ac, u32_2, 4U);
    pos = fdt_push_prop(blob, pos, off_sc, u32_2, 4U);

    pos = fdt_push_node(blob, pos, "memory@80000000");
    pos = fdt_push_prop(blob, pos, off_dt, "memory", 7U);
    pos = fdt_push_prop(blob, pos, off_reg, mem_reg, 16U);
    pos = fdt_push_u32(blob, pos, 2U); /* END_NODE */

    pos = fdt_push_node(blob, pos, "cpus");
    pos = fdt_push_prop(blob, pos, off_ac, u32_1, 4U);

    /* cpu@0 (okay), cpu@1 (no status => okay), cpu@2 (disabled => skipped), cpu@3 (okay) */
    cpu_reg[3] = 0U;
    pos = fdt_push_node(blob, pos, "cpu@0");
    pos = fdt_push_prop(blob, pos, off_dt, "cpu", 4U);
    pos = fdt_push_prop(blob, pos, off_reg, cpu_reg, 4U);
    pos = fdt_push_prop(blob, pos, off_st, "okay", 5U);
    pos = fdt_push_u32(blob, pos, 2U);

    cpu_reg[3] = 1U;
    pos = fdt_push_node(blob, pos, "cpu@1");
    pos = fdt_push_prop(blob, pos, off_dt, "cpu", 4U);
    pos = fdt_push_prop(blob, pos, off_reg, cpu_reg, 4U);
    pos = fdt_push_u32(blob, pos, 2U);

    cpu_reg[3] = 2U;
    pos = fdt_push_node(blob, pos, "cpu@2");
    pos = fdt_push_prop(blob, pos, off_dt, "cpu", 4U);
    pos = fdt_push_prop(blob, pos, off_reg, cpu_reg, 4U);
    pos = fdt_push_prop(blob, pos, off_st, "disabled", 9U);
    pos = fdt_push_u32(blob, pos, 2U);

    cpu_reg[3] = 3U;
    pos = fdt_push_node(blob, pos, "cpu@3");
    pos = fdt_push_prop(blob, pos, off_dt, "cpu", 4U);
    pos = fdt_push_prop(blob, pos, off_reg, cpu_reg, 4U);
    pos = fdt_push_u32(blob, pos, 2U);

    pos = fdt_push_u32(blob, pos, 2U); /* end cpus */
    pos = fdt_push_u32(blob, pos, 2U); /* end root */
    pos = fdt_push_u32(blob, pos, 9U); /* FDT_END */

    str_off = pos;
    memcpy(blob + str_off, strings, sizeof(strings));
    pos = str_off + sizeof(strings);
    while ((pos & 7U) != 0U) {
        blob[pos++] = 0;
    }

    fdt_put_be32(blob + 0, UINT32_C(0xd00dfeed));
    fdt_put_be32(blob + 4, (uint32_t)pos);
    fdt_put_be32(blob + 8, (uint32_t)st_off);
    fdt_put_be32(blob + 12, (uint32_t)str_off);
    fdt_put_be32(blob + 16, (uint32_t)rsv_off);
    fdt_put_be32(blob + 20, 17U);
    fdt_put_be32(blob + 24, 16U);
    fdt_put_be32(blob + 28, 0U);
    fdt_put_be32(blob + 32, (uint32_t)sizeof(strings));
    fdt_put_be32(blob + 36, (uint32_t)(str_off - st_off));

    CHECK(micros_fdt_parse_memory_map(blob, pos, &map) == MICROS_FDT_OK);
    CHECK(map.cpu_count == 3U);
    CHECK(map.cpu_hart_ids[0] == 0ULL);
    CHECK(map.cpu_hart_ids[1] == 1ULL);
    CHECK(map.cpu_hart_ids[2] == 3ULL);
    return 0;
}

static int test_cross_hart_priority_preemption(void)
{
    static struct micros_kernel_objects objects;
    struct micros_hart_handle harts[2];
    struct micros_process_handle procs[2];
    struct micros_thread_handle threads[2];
    struct micros_user_context uctx;
    struct micros_scheduler_return_plan plan;

    memset(&objects, 0, sizeof(objects));
    memset(&uctx, 0, sizeof(uctx));
    uctx.sepc = UINT64_C(0x40000000);
    uctx.sp = UINT64_C(0x7fffff00);

    CHECK(micros_kernel_objects_initialize(&objects, 1U, 2U) == MICROS_KERNEL_OBJECT_OK);
    for (size_t i = 0; i < 2U; ++i) {
        uintptr_t pbot = UINT64_C(0x80300000) + (uintptr_t)i * 0x10000U;
        uintptr_t ebot = pbot + 0x5000U;

        CHECK(micros_hart_register(&objects, i, &harts[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(
            micros_hart_install_trap_stacks(
                &objects, harts[i],
                pbot, pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE,
                ebot, ebot + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        CHECK(
            micros_scheduler_accounting_initialize(&objects, harts[i], 1000ULL)
                == MICROS_KERNEL_OBJECT_OK
        );
    }

    /* Admit low-priority thread[0] (prio 7) and blocked high-priority thread[1] (prio 2) on hart 0. */
    for (size_t i = 0; i < 2U; ++i) {
        uintptr_t kbot = UINT64_C(0x80400000) + (uintptr_t)i * 0x8000U;
        uint8_t prio = i == 0U ? 7U : 2U;

        CHECK(micros_process_create(&objects, &procs[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(micros_thread_create(&objects, procs[i], &threads[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(
            micros_thread_attach_execution_context(
                &objects, threads[i], kbot, kbot + MICROS_THREAD_KERNEL_STACK_SIZE, &uctx
            ) == MICROS_KERNEL_OBJECT_OK
        );
        CHECK(
            micros_thread_scheduler_admit(&objects, harts[0], threads[i], prio, 10000ULL, true)
                == MICROS_KERNEL_OBJECT_OK
        );
    }
    CHECK(
        micros_thread_runtime_flags_set(&objects, threads[1], MICROS_THREAD_RTS_INACTIVE)
            == MICROS_KERNEL_OBJECT_OK
    );

    /* Put hart 0 into U-mode running thread[0] (prio 7) while hart 1 stays in KERNEL accounting. */
    CHECK(micros_hart_plan_user_return(&objects, harts[0], &plan) == MICROS_KERNEL_OBJECT_OK);
    CHECK(plan.selected.slot == threads[0].slot && plan.selected.generation == threads[0].generation);
    micros_scheduler_apply_return_plan(&objects, &plan);
    CHECK(
        micros_scheduler_account_enter_thread(&objects, harts[0], threads[0], 1100ULL)
            == MICROS_KERNEL_OBJECT_OK
    );

    /* Hart 1 (in KERNEL mode) wakes high-priority thread[1] on remote hart 0 -> sets reschedule_pending! */
    CHECK(
        micros_thread_runtime_flags_unset(&objects, threads[1], MICROS_THREAD_RTS_INACTIVE)
            == MICROS_KERNEL_OBJECT_OK
    );
    CHECK(objects.harts[0].reschedule_pending);
    CHECK(objects.threads[threads[0].slot].runtime_flags == 0U);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Hart 0 traps on SSIP (still with remaining quantum > 0!) -> must immediately preempt to thread[1]! */
    CHECK(
        micros_scheduler_account_user_trap(&objects, harts[0], 1200ULL)
            == MICROS_KERNEL_OBJECT_OK
    );
    CHECK(objects.threads[threads[0].slot].remaining_counter_ticks > 0U);
    CHECK(micros_hart_plan_user_return(&objects, harts[0], &plan) == MICROS_KERNEL_OBJECT_OK);
    CHECK(plan.selected.slot == threads[1].slot && plan.selected.generation == threads[1].generation);
    micros_scheduler_apply_return_plan(&objects, &plan);
    CHECK(!objects.harts[0].reschedule_pending);
    CHECK(objects.harts[0].current_thread.slot == threads[1].slot);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);
    return 0;
}

static int test_steal_from_single_victim_respects_lock_scope(void)
{
    struct micros_kernel_objects objects;
    struct micros_hart_handle harts[3];
    struct micros_process_handle procs[3];
    struct micros_thread_handle threads[3];
    struct micros_user_context uctx;
    struct micros_thread_handle stolen = {0, 0};
    uint64_t online_mask = UINT64_C(0x7);

    memset(&objects, 0, sizeof(objects));
    memset(&uctx, 0, sizeof(uctx));
    uctx.sepc = UINT64_C(0x40000000);
    uctx.sp = UINT64_C(0x7fffff00);

    CHECK(micros_kernel_objects_initialize(&objects, 1U, 3U) == MICROS_KERNEL_OBJECT_OK);
    for (size_t i = 0; i < 3U; ++i) {
        uintptr_t pbot = UINT64_C(0x80300000) + (uintptr_t)i * 0x10000U;
        uintptr_t ebot = pbot + 0x5000U;

        CHECK(micros_hart_register(&objects, i, &harts[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(
            micros_hart_install_trap_stacks(
                &objects, harts[i],
                pbot, pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE,
                ebot, ebot + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
            ) == MICROS_KERNEL_OBJECT_OK
        );
        CHECK(
            micros_scheduler_accounting_initialize(&objects, harts[i], 1000ULL)
                == MICROS_KERNEL_OBJECT_OK
        );
    }

    /* Hart 0 runs threads[0] (prio 4) and queues threads[1] (prio 9); Hart 1 queues threads[2] (prio 2, higher!). */
    for (size_t i = 0; i < 3U; ++i) {
        uintptr_t kbot = UINT64_C(0x80400000) + (uintptr_t)i * 0x8000U;
        struct micros_hart_handle target = (i < 2U) ? harts[0] : harts[1];
        uint8_t prio = (i == 0U) ? 4U : ((i == 1U) ? 9U : 2U);

        CHECK(micros_process_create(&objects, &procs[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(micros_thread_create(&objects, procs[i], &threads[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(
            micros_thread_attach_execution_context(
                &objects, threads[i], kbot, kbot + MICROS_THREAD_KERNEL_STACK_SIZE, &uctx
            ) == MICROS_KERNEL_OBJECT_OK
        );
        CHECK(
            micros_thread_scheduler_admit(&objects, target, threads[i], prio, 10000ULL, true)
                == MICROS_KERNEL_OBJECT_OK
        );
    }
    objects.harts[0].current_thread = threads[0];
    objects.harts[0].trap.primary_stack_bottom = objects.threads[threads[0].slot].kernel_stack_bottom;
    objects.harts[0].trap.primary_stack_top = objects.threads[threads[0].slot].kernel_stack_top;
    objects.harts[0].accounting_owner = MICROS_SCHEDULER_ACCOUNTING_THREAD;
    objects.harts[0].accounted_thread = threads[0];

    /* Stealing from locked victim_slot 0 MUST steal threads[1] from Hart 0 and NEVER touch Hart 1! */
    CHECK(
        micros_smp_steal_from_victim_filtered(
            &objects, online_mask, harts[2], 0U, NULL, &stolen
        )
    );
    CHECK(stolen.slot == threads[1].slot && stolen.generation == threads[1].generation);
    CHECK(objects.harts[0].ready_count == 1U);
    CHECK(objects.harts[1].ready_count == 1U);
    CHECK(objects.harts[2].ready_count == 1U);
    CHECK(objects.threads[threads[2].slot].scheduler_hart.slot == 1U);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Hart 1 has only 1 queued thread and no current_thread -> must refuse to steal from victim 1. */
    CHECK(
        !micros_smp_steal_from_victim_filtered(
            &objects, online_mask, harts[2], 1U, NULL, &stolen
        )
    );
    CHECK(objects.harts[1].ready_count == 1U);
    return 0;
}

int main(void)
{
    if (test_ticket_lock_stress() != 0) return 1;
    if (test_other_harts_mask() != 0) return 1;
    if (test_work_stealing_and_idle_selection() != 0) return 1;
    if (test_fdt_cpus_discovery() != 0) return 1;
    if (test_cross_hart_priority_preemption() != 0) return 1;
    if (test_steal_from_single_victim_respects_lock_scope() != 0) return 1;
    return 0;
}
