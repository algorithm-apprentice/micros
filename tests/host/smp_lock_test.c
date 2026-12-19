#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/scheduler/sched_control_core.h"
#include "kernel/smp/smp_core.h"
#include "kernel/smp/smp_lock.h"
#include "kernel/thread/thread_control_core.h"
#include "micros/kernel_objects.h"
#include "micros/lockstat.h"
#include "micros/pm.h"
#include "micros/sched.h"
#include "micros/scheduler_core.h"
#include "micros/syscall_abi.h"
#include "micros/thread_control.h"
#include "servers/pm/pm_coordinator.h"
#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_core.h"
#include "servers/pm/pm_internal.h"
#include "servers/sched/sched_core.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* ---------- 1. Lock Hierarchy & Inversion Detection ---------- */

static bool test_lock_hierarchy_and_inversions(void)
{
    struct smp_lock_table tbl;
    struct micros_lockstat_snapshot snap;

    smp_lock_table_init(&tbl);

    /* Full strictly-ordered BKL-free nesting chain:
     * OBJECTS(1) -> MM(2) -> GRANT(3) -> FUTEX(4) -> RQ0(5) -> RQ3(5) -> PERF(6) */
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_OBJECTS));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_MM));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_GRANT));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_FUTEX));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 0U));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 3U));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_PERF));

    /* All invalid inversions / re-entries while holding locks must fail deterministically! */
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_PERF));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 2U));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_OBJECTS));

    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_PERF));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 1U)); /* 1 < 3 forbidden */
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_FUTEX));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 3U));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 0U));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_FUTEX));
    /* IRQ shares rank 3 with GRANT: cannot nest with GRANT(3). */
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_IRQ));
    /* IPC shares rank 4 with FUTEX: legal under GRANT(3) -> IPC(4) -> RQ(5),
     * and mutually exclusive (cannot nest) with FUTEX(4) or invert into GRANT(3)/MM(2). */
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_IPC));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_FUTEX));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_GRANT));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 2U));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_RQ_BASE + 2U));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_IPC));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_MM));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_GRANT));
    /* IRQ(3) -> IPC(4) -> RQ(5) under MM(2); inverting into MM(2) or OBJECTS(1) forbidden. */
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_IRQ));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_GRANT));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_MM));
    CHECK(smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_IPC));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_IPC));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_IRQ));
    CHECK(!smp_lock_acquire(&tbl, 0U, LOCK_DOMAIN_OBJECTS));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_MM));
    CHECK(smp_lock_release(&tbl, 0U, LOCK_DOMAIN_OBJECTS));

    /* Pair helper accepts unordered (3, 1) and acquires (1, 3) cleanly! */
    CHECK(smp_rq_lock_pair(&tbl, 1U, 3U, 1U));
    CHECK(smp_lock_is_held(&tbl, 1U, LOCK_DOMAIN_RQ_BASE + 1U));
    CHECK(smp_lock_is_held(&tbl, 1U, LOCK_DOMAIN_RQ_BASE + 3U));
    CHECK(smp_rq_unlock_pair(&tbl, 1U, 3U, 1U));
    CHECK(!smp_lock_is_held(&tbl, 1U, LOCK_DOMAIN_RQ_BASE + 1U));
    CHECK(!smp_lock_is_held(&tbl, 1U, LOCK_DOMAIN_RQ_BASE + 3U));

    /* Same-hart pair (2, 2) acquires once and releases once. */
    CHECK(smp_rq_lock_pair(&tbl, 2U, 2U, 2U));
    CHECK(smp_rq_unlock_pair(&tbl, 2U, 2U, 2U));

    smp_lock_note_bkl_bypass_syscall(&tbl);
    smp_lock_note_bkl_bypass_timer(&tbl);
    smp_lock_note_bkl_bypass_futex_wake(&tbl);
    smp_lock_note_bkl_bypass_grant(&tbl);
    smp_lock_note_bkl_bypass_ipc(&tbl);
    smp_lock_note_affinity_migration(&tbl);
    smp_lock_note_steal_success(&tbl);

    smp_lockstat_capture(&tbl, 4U, &snap);
    CHECK(snap.version == MICROS_LOCKSTAT_VERSION);
    CHECK(snap.size == sizeof(snap));
    CHECK(snap.online_harts == 4U);
    CHECK(snap.order_violations == 12U);
    CHECK(snap.bkl_bypass_syscalls == 1U);
    CHECK(snap.bkl_bypass_timers == 1U);
    CHECK(snap.bkl_bypass_futex_wakes == 1U);
    CHECK(snap.bkl_bypass_grants == 1U);
    CHECK(snap.bkl_bypass_ipc == 1U);
    CHECK(snap.affinity_migrations == 1U);
    CHECK(snap.steal_successes == 1U);
    CHECK(snap.locks[LOCK_DOMAIN_KERNEL].acquisitions == 0U);
    CHECK(snap.locks[LOCK_DOMAIN_OBJECTS].acquisitions == 1U);
    CHECK(snap.locks[LOCK_DOMAIN_OBJECTS].rank == LOCK_RANK_OBJECTS);
    CHECK(snap.locks[LOCK_DOMAIN_IRQ].acquisitions == 1U);
    CHECK(snap.locks[LOCK_DOMAIN_IRQ].rank == LOCK_RANK_IRQ);
    CHECK(snap.locks[LOCK_DOMAIN_IPC].acquisitions == 2U);
    CHECK(snap.locks[LOCK_DOMAIN_IPC].rank == LOCK_RANK_IPC);
    CHECK(snap.locks[LOCK_DOMAIN_RQ_BASE + 1U].acquisitions == 1U);
    CHECK(snap.locks[LOCK_DOMAIN_RQ_BASE + 2U].acquisitions == 2U);
    CHECK(snap.locks[LOCK_DOMAIN_RQ_BASE + 3U].acquisitions == 2U);
    return true;
}

/* ---------- 2. 4-Thread Concurrent Pair-Lock Deadlock-Freedom Stress Test ---------- */

struct stress_ctx {
    struct smp_lock_table *tbl;
    size_t hart_slot;
    uint64_t *shared_counters;
    bool ok;
};

static void *stress_worker(void *arg)
{
    struct stress_ctx *ctx = (struct stress_ctx *)arg;
    uint64_t rng = UINT64_C(0x9e3779b97f4a7c15) ^ ((uint64_t)ctx->hart_slot * 1315423911ULL);

    ctx->ok = true;
    for (int iter = 0; iter < 3000; ++iter) {
        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        size_t a = (size_t)((rng >> 16) & 3U);
        size_t b = (size_t)((rng >> 20) & 3U);

        /* Opposite-order pairs (a,b) vs (b,a) across 4 threads must NEVER deadlock! */
        if (!smp_rq_lock_pair(ctx->tbl, ctx->hart_slot, a, b)) {
            ctx->ok = false;
            return NULL;
        }
        ++ctx->shared_counters[a];
        if (b != a) {
            ++ctx->shared_counters[b];
        }
        if ((iter & 3) == 0) {
            if (!smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_PERF)) {
                ctx->ok = false;
                (void)smp_rq_unlock_pair(ctx->tbl, ctx->hart_slot, a, b);
                return NULL;
            }
            ++ctx->shared_counters[4];
            if (!smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_PERF)) {
                ctx->ok = false;
                (void)smp_rq_unlock_pair(ctx->tbl, ctx->hart_slot, a, b);
                return NULL;
            }
        }
        if (!smp_rq_unlock_pair(ctx->tbl, ctx->hart_slot, a, b)) {
            ctx->ok = false;
            return NULL;
        }
        if ((iter & 7) == 0) {
            if (!smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_FUTEX)) {
                ctx->ok = false;
                return NULL;
            }
            ++ctx->shared_counters[5];
            if (!smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_FUTEX)) {
                ctx->ok = false;
                return NULL;
            }
        } else if ((iter & 7) == 3) {
            /* BKL-free GRANT_COPY pattern: MM(1) -> GRANT(2). */
            if (!smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_MM)
                || !smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_GRANT)) {
                ctx->ok = false;
                return NULL;
            }
            ++ctx->shared_counters[6];
            if (!smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_GRANT)
                || !smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_MM)) {
                ctx->ok = false;
                return NULL;
            }
        } else if ((iter & 7) == 5) {
            /* BKL-free IPC wake pattern: IPC(3) -> RQ[a](4). */
            if (!smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_IPC)
                || !smp_lock_acquire(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_RQ_BASE + (uint32_t)a)) {
                ctx->ok = false;
                return NULL;
            }
            ++ctx->shared_counters[a];
            ++ctx->shared_counters[7];
            if (!smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_RQ_BASE + (uint32_t)a)
                || !smp_lock_release(ctx->tbl, ctx->hart_slot, LOCK_DOMAIN_IPC)) {
                ctx->ok = false;
                return NULL;
            }
        }
    }
    return NULL;
}

static bool test_multithread_lock_stress(void)
{
    struct smp_lock_table tbl;
    struct micros_lockstat_snapshot snap;
    uint64_t shared_counters[8] = {0};
    pthread_t th[4];
    struct stress_ctx ctx[4];

    smp_lock_table_init(&tbl);
    for (size_t i = 0U; i < 4U; ++i) {
        ctx[i].tbl = &tbl;
        ctx[i].hart_slot = i;
        ctx[i].shared_counters = shared_counters;
        ctx[i].ok = false;
        CHECK(pthread_create(&th[i], NULL, stress_worker, &ctx[i]) == 0);
    }
    for (size_t i = 0U; i < 4U; ++i) {
        CHECK(pthread_join(th[i], NULL) == 0);
        CHECK(ctx[i].ok);
    }
    smp_lockstat_capture(&tbl, 4U, &snap);
    CHECK(snap.order_violations == 0U);
    CHECK(shared_counters[4] == 4U * 750U);
    CHECK(shared_counters[5] == 4U * 375U);
    CHECK(shared_counters[6] == 4U * 375U);
    CHECK(shared_counters[7] == 4U * 375U);
    CHECK(snap.locks[LOCK_DOMAIN_PERF].acquisitions == 4U * 750U);
    CHECK(snap.locks[LOCK_DOMAIN_FUTEX].acquisitions == 4U * 375U);
    CHECK(snap.locks[LOCK_DOMAIN_MM].acquisitions == 4U * 375U);
    CHECK(snap.locks[LOCK_DOMAIN_GRANT].acquisitions == 4U * 375U);
    CHECK(snap.locks[LOCK_DOMAIN_IPC].acquisitions == 4U * 375U);
    CHECK(
        snap.locks[LOCK_DOMAIN_RQ_BASE + 0U].acquisitions
            + snap.locks[LOCK_DOMAIN_RQ_BASE + 1U].acquisitions
            + snap.locks[LOCK_DOMAIN_RQ_BASE + 2U].acquisitions
            + snap.locks[LOCK_DOMAIN_RQ_BASE + 3U].acquisitions
        == shared_counters[0] + shared_counters[1] + shared_counters[2] + shared_counters[3]
    );
    return true;
}

/* ---------- 3. Affinity-Aware Stealing & Thread Migration ---------- */

static bool test_affinity_steal_and_migrate(void)
{
    static struct micros_kernel_objects objects;
    struct micros_hart_handle harts[4];
    struct micros_process_handle proc;
    struct micros_thread_handle t_pinned, t_pair, t_cur;
    struct micros_user_context uctx;
    uint64_t online = UINT64_C(0x0f);
    uint64_t stored = 0U, eff = 0U;
    size_t target_slot = 99U;
    size_t victim = 99U;
    struct micros_thread_handle stolen = {0, 0};

    CHECK(smp_affinity_canonicalize(0x0fU, online, &stored, &eff) && stored == 0U && eff == 0x0fU);
    CHECK(smp_affinity_canonicalize(0x04U, online, &stored, &eff) && stored == 0x04U && eff == 0x04U);
    CHECK(!smp_affinity_canonicalize(0xf0U, online, &stored, &eff));
    CHECK(smp_affinity_allows_slot(0x04U, online, 2U));
    CHECK(!smp_affinity_allows_slot(0x04U, online, 1U));
    CHECK(smp_affinity_allows_slot(0U, online, 3U));

    memset(&objects, 0, sizeof(objects));
    memset(&uctx, 0, sizeof(uctx));
    uctx.sepc = UINT64_C(0x40001000);
    uctx.sp = UINT64_C(0x7ffff000);
    CHECK(kernel_objects_initialize(&objects, 8U, 4U) == KERNEL_OBJECT_OK);
    for (size_t i = 0U; i < 4U; ++i) {
        uintptr_t pbot = UINT64_C(0x81000000) + i * UINT64_C(0x10000);
        uintptr_t ebot = pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE;

        CHECK(hart_register(&objects, i, &harts[i]) == KERNEL_OBJECT_OK);
        CHECK(hart_install_trap_stacks(
            &objects, harts[i], pbot, pbot + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE,
            ebot, ebot + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
        ) == KERNEL_OBJECT_OK);
        objects.harts[i].trap_installed = true;
    }
    CHECK(process_create(&objects, &proc) == KERNEL_OBJECT_OK);
    CHECK(thread_create(&objects, proc, &t_cur) == KERNEL_OBJECT_OK);
    CHECK(thread_create(&objects, proc, &t_pinned) == KERNEL_OBJECT_OK);
    CHECK(thread_create(&objects, proc, &t_pair) == KERNEL_OBJECT_OK);

    for (size_t k = 0U; k < 3U; ++k) {
        struct micros_thread_handle th = (k == 0U) ? t_cur : ((k == 1U) ? t_pinned : t_pair);
        uintptr_t kbot = UINT64_C(0x82000000) + k * THREAD_KERNEL_STACK_SIZE;

        CHECK(thread_attach_execution_context(
            &objects, th, kbot, kbot + THREAD_KERNEL_STACK_SIZE, &uctx
        ) == KERNEL_OBJECT_OK);
        CHECK(thread_scheduler_admit(
            &objects, harts[0], th, SCHEDULER_PRIORITY_DEFAULT_USER, 100U, true
        ) == KERNEL_OBJECT_OK);
    }
    objects.harts[0].current_thread = t_cur;
    objects.harts[0].trap.primary_stack_bottom = objects.threads[t_cur.slot].kernel_stack_bottom;
    objects.harts[0].trap.primary_stack_top = objects.threads[t_cur.slot].kernel_stack_top;
    objects.harts[0].accounting_owner = SCHEDULER_ACCOUNTING_THREAD;
    objects.harts[0].accounted_thread = t_cur;
    objects.threads[t_pinned.slot].cpu_affinity_mask = UINT64_C(1) << 2U; /* ONLY CPU 2 */
    objects.threads[t_pair.slot].cpu_affinity_mask = (UINT64_C(1) << 1U) | (UINT64_C(1) << 3U); /* CPU 1 or 3 */

    /* Idle hart selection for mask {2} selects hart 2 ONLY! */
    CHECK(smp_select_idle_hart_for_mask(&objects, online, UINT64_C(1) << 2U, 0U, &target_slot));
    CHECK(target_slot == 2U);

    /* Hart 1 trying to steal from hart 0 skips t_pinned (CPU 2 only) and steals t_pair! */
    CHECK(smp_select_steal_candidate_filtered(&objects, online, 1U, NULL, &victim, &stolen));
    CHECK(victim == 0U && stolen.slot == t_pair.slot);
    CHECK(smp_steal_runnable_thread_filtered(&objects, online, harts[1], NULL, &stolen));
    CHECK(stolen.slot == t_pair.slot && objects.threads[t_pair.slot].scheduler_hart.slot == 1U);

    /* Hart 3 trying to steal from hart 0 cannot steal t_pinned (CPU 2 only)! */
    CHECK(!smp_select_steal_candidate_filtered(&objects, online, 3U, NULL, &victim, &stolen));

    /* Explicit migration moves t_pinned from hart 0 -> hart 2 cleanly! */
    CHECK(smp_migrate_thread_to_hart(&objects, t_pinned, harts[2]));
    CHECK(objects.threads[t_pinned.slot].scheduler_hart.slot == 2U);
    CHECK(objects.harts[2].ready_count == 1U);
    CHECK(objects.harts[0].ready_count == 1U);
    CHECK(kernel_objects_validate(&objects) == KERNEL_OBJECT_OK);
    CHECK(micros_scheduler_core_validate(&objects) == KERNEL_OBJECT_OK);
    return true;
}

/* ---------- 4. Decode + SCHED LOCKSTAT + VFS /proc/lockstat + PM AFFINITY ---------- */

static struct micros_lockstat_snapshot g_mock_ls;

static int64_t mock_sched_set_policy(
    void *ctx, endpoint_t ep, uint8_t prio, uint64_t qt, uint32_t fl
)
{
    (void)ctx; (void)ep; (void)prio; (void)qt; (void)fl;
    return SYSCALL_ABI_OK;
}

static int64_t mock_sched_lockstat(void *ctx, struct micros_lockstat_snapshot *out)
{
    (void)ctx;
    *out = g_mock_ls;
    return SYSCALL_ABI_OK;
}

static struct micros_lockstat_snapshot g_copied_ls;

static int64_t mock_sched_grant_copy_to(
    void *ctx, endpoint_t grantor, grant_t grant, const void *src, size_t size
)
{
    (void)ctx; (void)grantor; (void)grant;
    if (size != sizeof(g_copied_ls)) {
        return SYSCALL_ABI_ARGUMENT;
    }
    memcpy(&g_copied_ls, src, size);
    return SYSCALL_ABI_OK;
}

static bool mock_vfs_query_lockstat(void *ctx, struct micros_lockstat_snapshot *out)
{
    (void)ctx;
    *out = g_mock_ls;
    return true;
}

static uint64_t g_pm_ep_mask[PROCESS_CAPACITY];

static micros_runtime_result_t mock_pm_set_affinity(
    void *ctx, endpoint_t ep, uint64_t mask
)
{
    (void)ctx;
    uint32_t slot = ep & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    uint64_t eff = mask & UINT64_C(0x0f);
    if (eff == 0U || slot >= PROCESS_CAPACITY) {
        return SYSCALL_ABI_ARGUMENT;
    }
    g_pm_ep_mask[slot] = eff;
    return (micros_runtime_result_t)eff;
}

static micros_runtime_result_t mock_pm_get_affinity(void *ctx, endpoint_t ep)
{
    (void)ctx;
    uint32_t slot = ep & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1U);
    if (slot >= PROCESS_CAPACITY) {
        return SYSCALL_ABI_STATE;
    }
    return (micros_runtime_result_t)(g_pm_ep_mask[slot] != 0U ? g_pm_ep_mask[slot] : UINT64_C(0x0f));
}

static bool test_decode_lockstat_vfs_and_pm_affinity(void)
{
    /* 4a. Thread control decode for GETCPU / SET_AFFINITY / GET_AFFINITY */
    struct syscall_arguments args;
    struct thread_control_request treq;

    memset(&args, 0, sizeof(args));
    args.a7 = SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = THREAD_CONTROL_GETCPU;
    CHECK(thread_control_decode(&args, &treq) == SYSCALL_ABI_OK);
    CHECK(treq.command == THREAD_CONTROL_GETCPU);
    args.a1 = 1U;
    CHECK(thread_control_decode(&args, &treq) == SYSCALL_ABI_ARGUMENT);

    args.a0 = THREAD_CONTROL_SET_AFFINITY;
    args.a1 = 0U;
    CHECK(thread_control_decode(&args, &treq) == SYSCALL_ABI_ARGUMENT);
    args.a1 = 0x5U;
    CHECK(thread_control_decode(&args, &treq) == SYSCALL_ABI_OK);
    CHECK(treq.command == THREAD_CONTROL_SET_AFFINITY && treq.affinity_mask == 0x5U);

    args.a0 = THREAD_CONTROL_GET_AFFINITY;
    args.a1 = 0U;
    CHECK(thread_control_decode(&args, &treq) == SYSCALL_ABI_OK);
    CHECK(treq.command == THREAD_CONTROL_GET_AFFINITY);

    /* 4a-bis. Per-key futex waiter check for BKL-free FUTEX_WAKE fast path */
    {
        static struct micros_futex_table ftab;
        struct micros_process_handle proc = {.slot = 2U, .generation = 1U};
        struct micros_thread_handle th = {.slot = 3U, .generation = 1U};
        struct futex_key k1 = futex_key_private(proc, 0x40001000U);
        struct futex_key k2 = futex_key_private(proc, 0x40002000U);

        futex_table_init(&ftab);
        CHECK(!futex_has_waiter(&ftab, k1));
        CHECK(futex_wait_register(&ftab, th, k1, 0U));
        CHECK(futex_has_waiter(&ftab, k1));
        CHECK(!futex_has_waiter(&ftab, k2));
        CHECK(futex_cancel_thread(&ftab, th));
        CHECK(!futex_has_waiter(&ftab, k1));
    }

    /* 4b. SCHED_CONTROL decode + SCHED IPC handler for MICROS_SCHED_MESSAGE_LOCKSTAT */
    struct micros_sched_control_request sreq;
    memset(&args, 0, sizeof(args));
    args.a7 = SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = SCHED_CONTROL_LOCKSTAT;
    args.a1 = UINT64_C(0x40010000);
    args.a2 = sizeof(struct micros_lockstat_snapshot);
    CHECK(sched_control_decode(&args, &sreq) == SYSCALL_ABI_OK);
    CHECK(sreq.command == SCHED_CONTROL_LOCKSTAT);

    memset(&g_mock_ls, 0, sizeof(g_mock_ls));
    g_mock_ls.version = MICROS_LOCKSTAT_VERSION;
    g_mock_ls.size = sizeof(g_mock_ls);
    g_mock_ls.online_harts = 4U;
    g_mock_ls.bkl_bypass_syscalls = 42U;
    g_mock_ls.bkl_bypass_timers = 19U;
    g_mock_ls.bkl_bypass_futex_wakes = 77U;
    g_mock_ls.bkl_bypass_grants = 310U;
    g_mock_ls.bkl_bypass_ipc = 205U;
    g_mock_ls.affinity_migrations = 5U;
    g_mock_ls.steal_successes = 3U;
    g_mock_ls.order_violations = 0U;
    g_mock_ls.locks[LOCK_DOMAIN_KERNEL].acquisitions = 0U;
    g_mock_ls.locks[LOCK_DOMAIN_OBJECTS].acquisitions = 100U;
    g_mock_ls.locks[LOCK_DOMAIN_OBJECTS].rank = LOCK_RANK_OBJECTS;
    g_mock_ls.locks[LOCK_DOMAIN_IRQ].acquisitions = 37U;
    g_mock_ls.locks[LOCK_DOMAIN_IRQ].rank = LOCK_RANK_IRQ;
    g_mock_ls.locks[LOCK_DOMAIN_IPC].acquisitions = 211U;
    g_mock_ls.locks[LOCK_DOMAIN_IPC].rank = LOCK_RANK_IPC;
    g_mock_ls.locks[LOCK_DOMAIN_RQ_BASE + 2U].acquisitions = 88U;
    g_mock_ls.locks[LOCK_DOMAIN_RQ_BASE + 2U].rank = LOCK_RANK_RQ;

    static struct micros_sched_state sched_st;
    endpoint_t sched_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 4U);
    endpoint_t ctl_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 1U);
    CHECK(sched_state_initialize(&sched_st, sched_ep, ctl_ep));
    struct sched_backend sbe = {
        .set_policy = mock_sched_set_policy,
        .lockstat_query = mock_sched_lockstat,
        .grant_copy_to = mock_sched_grant_copy_to,
    };
    struct ipc_message req = {0}, resp = {0};
    req.source = ctl_ep;
    req.type = SCHED_MESSAGE_LOCKSTAT;
    wr32(&req.payload[0], SCHED_PROTOCOL_VERSION);
    wr32(&req.payload[8], 1U);
    wr32(&req.payload[12], sizeof(g_mock_ls));
    sched_handle_request(&sched_st, &sbe, &req, &resp);
    CHECK(resp.type == SCHED_MESSAGE_RESULT);
    CHECK((int32_t)rd32(&resp.payload[8]) == SCHED_RESULT_OK);
    CHECK(g_copied_ls.bkl_bypass_syscalls == 42U && g_copied_ls.affinity_migrations == 5U);

    /* 4c. VFS /proc/lockstat open + state_validate while open + read content */
    static struct vfs_core_test_context vfs;
    memset(&vfs, 0, sizeof(vfs));
    CHECK(vfs_core_test_initialize_full(&vfs));
    vfs.fixture.io.query_lockstat = mock_vfs_query_lockstat;
    {
        const char *path = "/proc/lockstat";
        struct vfs_request oreq = vfs_core_test_request(&vfs, VFS_MESSAGE_OPEN);
        struct vfs_result_action oact = {0};
        grant_t g = vfs_test_fixture_add_application_grant(
            &vfs.fixture, vfs.application_endpoint, GRANT_PERMISSION_READ,
            (const uint8_t *)path, strlen(path) + 1U
        );
        CHECK(g != GRANT_NONE);
        oreq.source = vfs.application_endpoint;
        oreq.grant = g;
        oreq.path_length = (uint32_t)(strlen(path) + 1U);
        oreq.open_flags = VFS_OPEN_READ;
        CHECK(vfs_handle_request(&vfs.state, &oreq, &vfs.fixture.io, &oact) == VFS_CORE_OK);
        CHECK(oact.result == VFS_RESULT_OK);
        /* Validate VFS state WHILE /proc/lockstat descriptor is open! */
        CHECK(vfs_state_validate(&vfs.state) == VFS_CORE_OK);

        uint8_t rbuf[1024];
        memset(rbuf, 0, sizeof(rbuf));
        grant_t rg = vfs_test_fixture_add_application_grant(
            &vfs.fixture, vfs.application_endpoint, GRANT_PERMISSION_WRITE,
            rbuf, sizeof(rbuf) - 1U
        );
        struct vfs_request rreq = vfs_core_test_request(&vfs, VFS_MESSAGE_READ);
        struct vfs_result_action ract = {0};
        rreq.source = vfs.application_endpoint;
        rreq.descriptor = oact.descriptor;
        rreq.grant = rg;
        rreq.count = (uint32_t)(sizeof(rbuf) - 1U);
        CHECK(vfs_handle_request(&vfs.state, &rreq, &vfs.fixture.io, &ract) == VFS_CORE_OK);
        CHECK(ract.result == VFS_RESULT_OK && ract.transferred_count > 0U);
        uint8_t *gbytes = vfs_test_fixture_application_bytes(&vfs.fixture, rg);
        CHECK(gbytes != NULL && ract.transferred_count < sizeof(rbuf));
        memcpy(rbuf, gbytes, (size_t)ract.transferred_count);
        rbuf[ract.transferred_count] = '\0';
        const char *txt = (const char *)rbuf;
        CHECK(strstr(txt, "kernel\t0\t0\t") != NULL);
        CHECK(strstr(txt, "objects\t1\t100\t") != NULL);
        CHECK(strstr(txt, "irq\t3\t37\t") != NULL);
        CHECK(strstr(txt, "ipc\t4\t211\t") != NULL);
        CHECK(strstr(txt, "bkl_bypass_syscalls 42\n") != NULL);
        CHECK(strstr(txt, "bkl_bypass_timers 19\n") != NULL);
        CHECK(strstr(txt, "bkl_bypass_futex_wakes 77\n") != NULL);
        CHECK(strstr(txt, "bkl_bypass_grants 310\n") != NULL);
        CHECK(strstr(txt, "bkl_bypass_ipc 205\n") != NULL);
        CHECK(strstr(txt, "affinity_migrations 5\n") != NULL);
        CHECK(strstr(txt, "order_violations 0\n") != NULL);
        CHECK(strstr(txt, "rq2\t5\t88\t") != NULL);
    }
    /* 4c-bis. Chunked 512-byte BUFSIZ reads of /proc/lockstat must not tear when live
     * counters grow across a power of 10 between sequential read() calls. */
    {
        struct micros_lockstat_snapshot saved_ls = g_mock_ls;
        const char *path = "/proc/lockstat";
        struct vfs_request oreq = vfs_core_test_request(&vfs, VFS_MESSAGE_OPEN);
        struct vfs_result_action oact = {0};
        grant_t g = vfs_test_fixture_add_application_grant(
            &vfs.fixture, vfs.application_endpoint, GRANT_PERMISSION_READ,
            (const uint8_t *)path, strlen(path) + 1U
        );
        CHECK(g != GRANT_NONE);
        for (uint32_t d = 1U; d < LOCK_DOMAIN_COUNT; ++d) {
            g_mock_ls.locks[d].acquisitions = 999999U;
            g_mock_ls.locks[d].contentions = 99999U;
            g_mock_ls.locks[d].max_spins = 9999U;
        }
        g_mock_ls.bkl_bypass_syscalls = 999999U;
        g_mock_ls.bkl_bypass_timers = 99999U;
        g_mock_ls.bkl_bypass_futex_wakes = 99999U;
        g_mock_ls.bkl_bypass_grants = 999999U;
        g_mock_ls.bkl_bypass_ipc = 999999U;
        g_mock_ls.affinity_migrations = 99U;
        g_mock_ls.steal_successes = 9999U;
        g_mock_ls.order_violations = 0U;

        oreq.source = vfs.application_endpoint;
        oreq.grant = g;
        oreq.path_length = (uint32_t)(strlen(path) + 1U);
        oreq.open_flags = VFS_OPEN_READ;
        CHECK(vfs_handle_request(&vfs.state, &oreq, &vfs.fixture.io, &oact) == VFS_CORE_OK);
        CHECK(oact.result == VFS_RESULT_OK);

        uint8_t combined[1024];
        size_t total = 0U;
        memset(combined, 0, sizeof(combined));
        for (int chunk = 0; chunk < 4; ++chunk) {
            uint8_t cbuf[512];
            memset(cbuf, 0, sizeof(cbuf));
            grant_t rg = vfs_test_fixture_add_application_grant(
                &vfs.fixture, vfs.application_endpoint, GRANT_PERMISSION_WRITE,
                cbuf, sizeof(cbuf)
            );
            struct vfs_request rreq = vfs_core_test_request(&vfs, VFS_MESSAGE_READ);
            struct vfs_result_action ract = {0};
            rreq.source = vfs.application_endpoint;
            rreq.descriptor = oact.descriptor;
            rreq.grant = rg;
            rreq.count = sizeof(cbuf);
            CHECK(vfs_handle_request(&vfs.state, &rreq, &vfs.fixture.io, &ract) == VFS_CORE_OK);
            CHECK(ract.result == VFS_RESULT_OK);
            if (ract.transferred_count == 0U) {
                break;
            }
            uint8_t *gbytes = vfs_test_fixture_application_bytes(&vfs.fixture, rg);
            CHECK(gbytes != NULL && total + (size_t)ract.transferred_count < sizeof(combined));
            memcpy(combined + total, gbytes, (size_t)ract.transferred_count);
            total += (size_t)ract.transferred_count;
            /* Grow counters across powers of 10 between read #1 and read #2. */
            if (chunk == 0) {
                g_mock_ls.locks[LOCK_DOMAIN_IPC].acquisitions = 10000000U;
                g_mock_ls.locks[LOCK_DOMAIN_MM].max_spins = 123456U;
            }
        }
        combined[total] = '\0';
        CHECK(total > 512U);
        CHECK(strstr((const char *)combined, "\naffinity_migrations 99\n") != NULL);
        CHECK(strstr((const char *)combined, "\norder_violations 0\n") != NULL);
        g_mock_ls = saved_ls;
    }

    /* 4d. PM MICROS_PM_MESSAGE_AFFINITY: GET, SET, privilege & PID-ns isolation */
    static struct pm_table table;
    static struct micros_pm_coordinator coord;
    struct pm_coordinator_bindings bindings = {
        .self = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 1U),
        .vm = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 2U),
        .vfs = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 3U),
    };
    const struct pm_coordinator_backend pm_be = {
        .set_affinity = mock_pm_set_affinity,
        .get_affinity = mock_pm_get_affinity,
    };
    endpoint_t init_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 7U);
    endpoint_t user_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 8U);
    struct pm_process_handle init_h = {0}, user_h = {0};
    struct pm_command_name cmd_init = {.length = 4U, .bytes = "init"};
    struct pm_command_name cmd_app = {.length = 3U, .bytes = "app"};
    struct pm_spawn_activation_plan aplan;
    struct pm_coordinator_response pm_resp = {0};
    uint64_t init_pid = 0U, dummy_tok = 0U;

    memset(g_pm_ep_mask, 0, sizeof(g_pm_ep_mask));
    CHECK(pm_table_initialize(&table) == PM_MODEL_OK);
    CHECK(pm_coordinator_initialize(&coord, &table, &bindings) == PM_COORDINATOR_OK);
    table.runtime_enabled = true;
    CHECK(pm_begin_init_named(&table, &cmd_init, &init_h, &init_pid) == PM_MODEL_OK);
    table.records[init_h.slot].spawn_stage = PM_SPAWN_PM_VFS_COMMITTED;
    table.records[init_h.slot].spawn.kernel_transaction = 1U;
    table.records[init_h.slot].spawn.vfs_image_token = 1U;
    table.records[init_h.slot].spawn.vm_load_token = 100U;
    table.records[init_h.slot].spawn.mapping_generation = 1U;
    table.records[init_h.slot].spawn.vfs_descriptor_token = 1U;
    table.records[init_h.slot].spawn.kernel_prepared_token = 1U;
    table.records[init_h.slot].spawn.pm_vfs_commit_token = 1U;
    table.records[init_h.slot].spawn.prepared_endpoint = init_ep;
    CHECK(pm_spawn_prepare_activation(&table, init_h, init_ep, &aplan) == PM_MODEL_OK);
    pm_spawn_commit_activation(&aplan, &dummy_tok);
    CHECK(pm_fork_complete(&table, init_h, &cmd_app, 2U, user_ep, 200U, 2U, &user_h) == PM_MODEL_OK);
    table.records[user_h.slot].ruid = 1000U;
    table.records[user_h.slot].euid = 1000U;
    table.records[user_h.slot].suid = 1000U;

    /* Root sets user (pid 2) affinity to 0x05 -> OK! */
    memset(&req, 0, sizeof(req));
    req.source = init_ep;
    req.type = PM_MESSAGE_AFFINITY;
    req.reply_token = 10U;
    wr32(&req.payload[0], PM_PROTOCOL_VERSION);
    wr32(&req.payload[4], PM_AFFINITY_SET);
    wr64(&req.payload[8], 2U);
    wr64(&req.payload[16], 0x05U);
    CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
          == PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_OK);
    CHECK(rd64(&pm_resp.message.payload[16]) == 0x05U);

    /* Query pid 2 affinity -> returns 0x05! */
    wr32(&req.payload[4], PM_AFFINITY_GET);
    wr64(&req.payload[16], 0U);
    CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
          == PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_OK);
    CHECK(rd64(&pm_resp.message.payload[16]) == 0x05U);

    /* Non-root user_ep trying to set root init (pid 1) affinity -> ACCESS (EPERM)! */
    req.source = user_ep;
    wr32(&req.payload[4], PM_AFFINITY_SET);
    wr64(&req.payload[8], 1U);
    wr64(&req.payload[16], 0x01U);
    CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
          == PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_ACCESS);

    /* Invalid CPU mask (0xf0 outside 0x0f) -> MALFORMED (EINVAL)! */
    req.source = init_ep;
    wr64(&req.payload[8], 2U);
    wr64(&req.payload[16], 0xf0U);
    CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
          == PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_MALFORMED);

    /* Child PID-namespace isolation: process inside child PID ns cannot see or modify host PID 1 */
    {
        table.pid_ns[1].in_use = 1U;
        table.pid_ns[1].refcount = 1U;
        table.pid_ns[1].last_ns_pid = 1U;
        table.pid_ns[1].init_process = user_h;
        --table.pid_ns[0].refcount;
        table.container[user_h.slot].pid_ns = 1U;
        table.container[user_h.slot].ns_pid = 1U;
        table.records[user_h.slot].ruid = 0U;
        table.records[user_h.slot].euid = 0U;
        table.records[user_h.slot].suid = 0U;

        /* Inside child_pid_ns, pid 1 resolves to user_h itself (not host init), and pid 2 is NOT_FOUND! */
        req.source = user_ep;
        wr32(&req.payload[4], PM_AFFINITY_GET);
        wr64(&req.payload[8], 1U);
        wr64(&req.payload[16], 0U);
        CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
              == PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_OK);
        CHECK(rd64(&pm_resp.message.payload[16]) == 0x05U);

        wr64(&req.payload[8], 2U);
        CHECK(pm_coordinator_affinity_request(&coord, &pm_be, NULL, &req, &pm_resp)
              == PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&pm_resp.message.payload[8]) == PM_RESULT_NOT_FOUND);
    }
    return true;
}

int main(void)
{
    if (!test_lock_hierarchy_and_inversions()) {
        return 1;
    }
    if (!test_multithread_lock_stress()) {
        return 1;
    }
    if (!test_affinity_steal_and_migrate()) {
        return 1;
    }
    if (!test_decode_lockstat_vfs_and_pm_affinity()) {
        return 1;
    }
    printf("smp_lock_test: PASS\n");
    return 0;
}
