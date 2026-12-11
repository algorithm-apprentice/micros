#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/thread/thread_control_core.h"
#include "micros/endpoint.h"
#include "micros/ipc_core.h"
#include "micros/kernel_objects.h"
#include "micros/scheduler_core.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return 1; \
        } \
    } while (0)

static int test_decode_all_commands(void)
{
    struct micros_syscall_arguments args;
    struct micros_thread_control_request req;

    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;

    /* CREATE valid & invalid */
    args.a0 = MICROS_THREAD_CONTROL_CREATE;
    args.a1 = 0x40001000ULL;
    args.a2 = 0x50010000ULL;
    args.a3 = 0xdeadbeefULL;
    args.a4 = 0x50002000ULL;
    args.a5 = 0x50003000ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(req.command == MICROS_THREAD_CONTROL_CREATE);
    CHECK(req.entry_pc == args.a1 && req.stack_top == args.a2);
    CHECK(req.arg0 == args.a3 && req.tp_value == args.a4 && req.output_address == args.a5);

    args.a2 = 0x50010008ULL; /* unaligned stack */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a2 = 0x50010000ULL;
    args.a1 = 0x40001001ULL; /* odd PC */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a1 = 0x40001000ULL;
    args.a5 = 0x50003004ULL; /* unaligned token_out */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a5 = 0ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    args.a6 = 1ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* EXIT */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_EXIT;
    args.a1 = 0x50001004ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(req.clear_tid_address == 0x50001004ULL);
    args.a1 = 0x50001002ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* YIELD */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_YIELD;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    args.a1 = 1ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* FUTEX_WAIT */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_FUTEX_WAIT;
    args.a1 = 0x50002000ULL;
    args.a2 = 42ULL;
    args.a3 = 1000000ULL;
    args.a4 = MICROS_FUTEX_SHARED;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(req.futex_uaddr == args.a1 && req.futex_expected == 42U);
    CHECK(req.futex_timeout_ns == 1000000ULL && req.futex_flags == MICROS_FUTEX_SHARED);
    args.a4 = 2ULL; /* unknown flag */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a4 = 0ULL;
    args.a2 = UINT64_C(1) << 32; /* > UINT32_MAX */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* FUTEX_WAKE */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_FUTEX_WAKE;
    args.a1 = 0x50002000ULL;
    args.a2 = 1ULL;
    args.a3 = MICROS_FUTEX_PRIVATE;
    args.a4 = 0x50002010ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(req.futex_max_wake == 1U && req.output_address == 0x50002010ULL);
    args.a4 = 0x50002012ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* SELF, TERMINATE_SIBLINGS, INTERRUPT */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_SELF;
    args.a1 = 0x50004000ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    args.a1 = 0x50004004ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_TERMINATE_SIBLINGS;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);

    args.a0 = MICROS_THREAD_CONTROL_INTERRUPT;
    args.a1 = micros_thread_token_encode(3U, 7U);
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_thread_token_slot(req.target_thread_token) == 3U);
    CHECK(micros_thread_token_generation(req.target_thread_token) == 7U);
    args.a1 = (UINT64_C(1) << 48) | micros_thread_token_encode(3U, 7U);
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a1 = 0ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* CPUTIME */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_THREAD_CONTROL;
    args.a0 = MICROS_THREAD_CONTROL_CPUTIME;
    args.a1 = 0ULL; /* self */
    args.a2 = 0x50004000ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(req.command == MICROS_THREAD_CONTROL_CPUTIME);
    CHECK(req.target_thread_token == 0ULL && req.output_address == 0x50004000ULL);
    args.a1 = micros_thread_token_encode(4U, 9U);
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_thread_token_slot(req.target_thread_token) == 4U);
    CHECK(micros_thread_token_generation(req.target_thread_token) == 9U);
    args.a2 = 0x50004004ULL; /* unaligned */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a2 = 0ULL; /* null output */
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a2 = 0x50004000ULL;
    args.a1 = (UINT64_C(1) << 48) | micros_thread_token_encode(4U, 9U);
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a1 = 0ULL;
    args.a3 = 1ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);

    args.a0 = 99ULL;
    CHECK(micros_thread_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    return 0;
}

static int test_futex_fifo_shared_and_timeouts(void)
{
    struct micros_futex_table table;
    struct micros_process_handle p1 = {1U, 1U};
    struct micros_process_handle p2 = {2U, 1U};
    struct micros_thread_handle t1 = {10U, 1U};
    struct micros_thread_handle t2 = {2U, 3U};
    struct micros_thread_handle t3 = {7U, 2U};
    struct micros_thread_handle t4 = {5U, 1U};
    struct micros_thread_handle woken[4];
    struct micros_futex_key kp1 = micros_futex_key_private(p1, 0x50000100ULL);
    struct micros_futex_key kp2 = micros_futex_key_private(p2, 0x50000100ULL);
    struct micros_futex_key ksh = micros_futex_key_shared(0x81234100ULL);
    size_t n;

    micros_futex_table_init(&table);
    CHECK(!micros_futex_keys_equal(&kp1, &kp2));
    CHECK(!micros_futex_keys_equal(&kp1, &ksh));

    /* Register t1, t2, t3 in non-monotonic slot order on kp1 -> FIFO wake must return t1, t2, t3! */
    CHECK(micros_futex_wait_register(&table, t1, kp1, 1000ULL));
    CHECK(!micros_futex_wait_register(&table, t1, kp1, 1000ULL)); /* duplicate rejected */
    CHECK(micros_futex_wait_register(&table, t2, kp1, 500ULL));
    CHECK(micros_futex_wait_register(&table, t3, kp1, 0ULL));
    CHECK(micros_futex_wait_register(&table, t4, kp2, 200ULL));
    CHECK(table.active_count == 4U);
    CHECK(micros_futex_thread_is_waiting(&table, t2));

    /* Wake 1 on kp1 -> must pick t1 (lowest sequence, even though slot 10 > slot 2). */
    n = micros_futex_wake(&table, kp1, 1U, woken, 4U);
    CHECK(n == 1U && woken[0].slot == t1.slot && woken[0].generation == t1.generation);
    CHECK(table.active_count == 3U);

    /* Expire timeouts at tick 600 -> must expire t2 (500) and t4 (200), leaving t3 (infinite). */
    n = micros_futex_expire_timeouts(&table, 600ULL, woken, 4U);
    CHECK(n == 2U && table.active_count == 1U);
    CHECK(!micros_futex_thread_is_waiting(&table, t2));
    CHECK(!micros_futex_thread_is_waiting(&table, t4));
    CHECK(micros_futex_thread_is_waiting(&table, t3));

    /* Cancel t3 (with wrong generation first -> false, then right generation -> true). */
    CHECK(!micros_futex_cancel_thread(&table, (struct micros_thread_handle){7U, 99U}));
    CHECK(micros_futex_cancel_thread(&table, t3));
    CHECK(table.active_count == 0U);

    /* Shared futex across two processes wakes both. */
    CHECK(micros_futex_wait_register(&table, t1, ksh, 0ULL));
    CHECK(micros_futex_wait_register(&table, t4, ksh, 0ULL));
    n = micros_futex_wake(&table, ksh, UINT32_MAX, woken, 4U);
    CHECK(n == 2U && woken[0].slot == t1.slot && woken[1].slot == t4.slot);
    CHECK(table.active_count == 0U);
    return 0;
}

static int test_multithread_process_helpers_and_deadlock(void)
{
    static struct micros_kernel_objects objects;
    struct micros_hart_handle hart;
    struct micros_process_handle p_app;
    struct micros_thread_handle th[4];
    struct micros_thread_handle collected[8];
    struct micros_thread_handle found;
    struct micros_user_context uctx;
    micros_endpoint_t app_ep = 0x1001U;
    micros_endpoint_t srv_ep = 0x1002U;
    size_t count = 0;

    memset(&objects, 0, sizeof(objects));
    memset(&uctx, 0, sizeof(uctx));
    uctx.sepc = 0x40000000ULL;
    uctx.sp = 0x7fffff00ULL;

    CHECK(micros_kernel_objects_initialize(&objects, MICROS_PROCESS_MAX_THREADS, 2U)
        == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_hart_register(&objects, 0U, &hart) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_hart_install_trap_stacks(
        &objects, hart, 0x80300000ULL, 0x80300000ULL + MICROS_PRIMARY_TRAP_STACK_MIN_SIZE,
        0x80305000ULL, 0x80305000ULL + MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE
    ) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_scheduler_accounting_initialize(&objects, hart, 1000ULL)
        == MICROS_KERNEL_OBJECT_OK);

    CHECK(micros_process_create(&objects, &p_app) == MICROS_KERNEL_OBJECT_OK);

    /* Create 4 threads in p_app */
    for (size_t i = 0; i < 4U; ++i) {
        uintptr_t kbot = 0x80400000ULL + (uintptr_t)i * 0x8000U;

        CHECK(micros_thread_create(&objects, p_app, &th[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(micros_thread_attach_execution_context(
            &objects, th[i], kbot, kbot + MICROS_THREAD_KERNEL_STACK_SIZE, &uctx
        ) == MICROS_KERNEL_OBJECT_OK);
        CHECK(micros_thread_scheduler_admit(&objects, hart, th[i], 7U, 10000ULL, true)
            == MICROS_KERNEL_OBJECT_OK);
    }

    CHECK(objects.processes[p_app.slot].live_thread_count == 4U);
    CHECK(objects.processes[p_app.slot].sole_thread.generation == 0U);
    CHECK(micros_process_collect_live_threads(&objects, p_app, collected, 8U, &count));
    CHECK(count == 4U);
    CHECK(micros_process_find_first_live_thread(&objects, p_app, &found));
    CHECK(found.slot == th[0].slot && found.generation == th[0].generation);

    /* Verify MICROS_THREAD_RTS_FUTEX is accepted by scheduler validation! */
    CHECK(micros_thread_runtime_flags_set(&objects, th[1], MICROS_THREAD_RTS_FUTEX)
        == MICROS_KERNEL_OBJECT_OK);
    CHECK(!objects.threads[th[1].slot].ready_linked);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_thread_runtime_flags_unset(&objects, th[1], MICROS_THREAD_RTS_FUTEX)
        == MICROS_KERNEL_OBJECT_OK);
    CHECK(objects.threads[th[1].slot].ready_linked);
    CHECK(micros_scheduler_core_validate(&objects) == MICROS_KERNEL_OBJECT_OK);

    /* Mark th[0] blocked in WAIT and th[2] blocked in FORK on srv_ep -> by-type selects exact thread! */
    CHECK(micros_thread_runtime_flags_set(&objects, th[0], MICROS_THREAD_RTS_INACTIVE)
        == MICROS_KERNEL_OBJECT_OK);
    objects.threads[th[0].slot].runtime_flags = MICROS_THREAD_RTS_IPC_REPLY;
    objects.threads[th[0].slot].ipc_reply_callee = srv_ep;
    objects.threads[th[0].slot].ipc_reply_token = 0x1111ULL;
    objects.threads[th[0].slot].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
    objects.threads[th[0].slot].ipc_call_type = 10U;

    CHECK(micros_thread_runtime_flags_set(&objects, th[2], MICROS_THREAD_RTS_INACTIVE)
        == MICROS_KERNEL_OBJECT_OK);
    objects.threads[th[2].slot].runtime_flags = MICROS_THREAD_RTS_IPC_REPLY;
    objects.threads[th[2].slot].ipc_reply_callee = srv_ep;
    objects.threads[th[2].slot].ipc_reply_token = 0x1234ULL;
    objects.threads[th[2].slot].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
    objects.threads[th[2].slot].ipc_call_type = 20U;

    CHECK(micros_process_find_ipc_reply_thread_by_type(&objects, p_app, srv_ep, 20U, &found));
    CHECK(found.slot == th[2].slot && found.generation == th[2].generation);
    CHECK(micros_process_find_ipc_reply_thread_by_type(&objects, p_app, srv_ep, 10U, &found));
    CHECK(found.slot == th[0].slot && found.generation == th[0].generation);
    CHECK(!micros_process_find_ipc_reply_thread_by_type(&objects, p_app, srv_ep, 30U, &found));
    CHECK(!micros_process_find_ipc_reply_thread(&objects, p_app, app_ep, &found));
    return 0;
}

int main(void)
{
    if (test_decode_all_commands() != 0) return 1;
    if (test_futex_fifo_shared_and_timeouts() != 0) return 1;
    if (test_multithread_process_helpers_and_deadlock() != 0) return 1;
    return 0;
}
