#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/scheduler/sched_control_core.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/load_info.h"
#include "micros/sched.h"
#include "micros/scheduler_core.h"
#include "micros/syscall_abi.h"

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

struct sched_control_fixture {
    struct micros_kernel_objects objects;
    struct micros_endpoint_registry registry;
    struct micros_sched_control_state state;
    struct micros_hart_handle hart;
    struct micros_process_handle launcher_proc;
    struct micros_process_handle sched_proc;
    struct micros_process_handle worker_a_proc;
    struct micros_process_handle worker_b_proc;
    struct micros_thread_handle launcher_thread;
    struct micros_thread_handle sched_thread;
    struct micros_thread_handle worker_a_thread;
    struct micros_thread_handle worker_b_thread;
    micros_endpoint_t launcher_ep;
    micros_endpoint_t sched_ep;
    micros_endpoint_t worker_a_ep;
    micros_endpoint_t worker_b_ep;
};

static struct sched_control_fixture fixture_storage;

static bool create_proc_thread(
    struct sched_control_fixture *f,
    uint8_t profile_id,
    uint8_t priority,
    uint64_t quantum,
    size_t slot_index,
    struct micros_process_handle *proc_out,
    struct micros_thread_handle *thread_out,
    micros_endpoint_t *ep_out
)
{
    struct micros_user_context context;
    uintptr_t stack_bottom =
        UINT64_C(0x10000000) + slot_index * UINT64_C(0x8000);

    memset(&context, 0, sizeof(context));
    EXPECT_TRUE(
        micros_process_create(&f->objects, proc_out)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_endpoint_reserve(&f->registry, &f->objects, *proc_out, ep_out)
            == MICROS_ENDPOINT_OK
    );
    EXPECT_TRUE(
        micros_endpoint_install_profile(
            &f->registry,
            &f->objects,
            *proc_out,
            profile_id
        ) == MICROS_ENDPOINT_OK
    );
    EXPECT_TRUE(
        micros_endpoint_activate(&f->registry, &f->objects, *ep_out)
            == MICROS_ENDPOINT_OK
    );
    EXPECT_TRUE(
        micros_thread_create(&f->objects, *proc_out, thread_out)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_thread_attach_execution_context(
            &f->objects,
            *thread_out,
            stack_bottom,
            stack_bottom + UINT64_C(0x4000),
            &context
        ) == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_thread_scheduler_admit(
            &f->objects,
            f->hart,
            *thread_out,
            priority,
            quantum,
            true
        ) == MICROS_KERNEL_OBJECT_OK
    );
    return true;
}

static bool setup_fixture(struct sched_control_fixture *f)
{
    static const struct micros_privilege_profile profiles[] = {
        {
            .id = MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .name = "BOOTSTRAP_LAUNCHER",
            .operations =
                MICROS_PRIVILEGE_OPERATION_RECEIVE
                | MICROS_PRIVILEGE_OPERATION_REPLY,
            .kernel_operations = MICROS_KERNEL_OPERATION_BOOTSTRAP_CONTROL,
        },
        {
            .id = MICROS_PRIVILEGE_PROFILE_SCHED,
            .name = "SCHED",
            .operations =
                MICROS_PRIVILEGE_OPERATION_RECEIVE
                | MICROS_PRIVILEGE_OPERATION_CALL
                | MICROS_PRIVILEGE_OPERATION_REPLY
                | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE,
            .call_targets =
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            .kernel_operations = MICROS_KERNEL_OPERATION_SCHED_CONTROL,
        },
        {
            .id = MICROS_PRIVILEGE_PROFILE_APPLICATION,
            .name = "APPLICATION",
            .operations = MICROS_PRIVILEGE_OPERATION_CALL,
            .call_targets =
                UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_SCHED,
        },
    };

    memset(f, 0, sizeof(*f));
    EXPECT_TRUE(
        micros_endpoint_registry_initialize(
            &f->registry,
            profiles,
            sizeof(profiles) / sizeof(profiles[0])
        ) == MICROS_ENDPOINT_OK
    );
    EXPECT_TRUE(
        micros_kernel_objects_initialize(&f->objects, 1, 1)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_hart_register(&f->objects, 0, &f->hart)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_hart_install_trap_stacks(
            &f->objects,
            f->hart,
            UINT64_C(0x01000000),
            UINT64_C(0x01004000),
            UINT64_C(0x02000000),
            UINT64_C(0x02001000)
        ) == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_scheduler_accounting_initialize(&f->objects, f->hart, 100)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        create_proc_thread(
            f,
            MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,
            2,
            100000,
            0,
            &f->launcher_proc,
            &f->launcher_thread,
            &f->launcher_ep
        )
    );
    EXPECT_TRUE(
        create_proc_thread(
            f,
            MICROS_PRIVILEGE_PROFILE_SCHED,
            MICROS_SCHED_SERVER_PRIORITY,
            100000,
            1,
            &f->sched_proc,
            &f->sched_thread,
            &f->sched_ep
        )
    );
    EXPECT_TRUE(
        create_proc_thread(
            f,
            MICROS_PRIVILEGE_PROFILE_APPLICATION,
            8,
            50000,
            2,
            &f->worker_a_proc,
            &f->worker_a_thread,
            &f->worker_a_ep
        )
    );
    EXPECT_TRUE(
        create_proc_thread(
            f,
            MICROS_PRIVILEGE_PROFILE_APPLICATION,
            8,
            50000,
            3,
            &f->worker_b_proc,
            &f->worker_b_thread,
            &f->worker_b_ep
        )
    );
    micros_sched_control_reset(&f->state);
    return true;
}

static bool test_decode(void)
{
    struct micros_syscall_arguments args;
    struct micros_sched_control_request req;

    /* Valid ATTACH */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_ATTACH;
    args.a1 = 16;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(req.command == MICROS_SCHED_CONTROL_ATTACH);
    EXPECT_TRUE(req.balance_interval_ticks == 16);

    /* Reject zero balance interval and non-zero reserved arg */
    args.a1 = 0;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    args.a1 = 16;
    args.a2 = 1;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );

    /* Valid SET_POLICY */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_SET_POLICY;
    args.a1 = 0x10002u;
    args.a2 = 7;
    args.a3 = 20000;
    args.a4 = MICROS_SCHED_CONTROL_FLAG_MANAGE;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(req.priority == 7);
    EXPECT_TRUE(req.quantum_counter_ticks == 20000);
    EXPECT_TRUE(req.flags == MICROS_SCHED_CONTROL_FLAG_MANAGE);

    /* Reject priority < 5 (SCHED server priority protection) */
    args.a2 = MICROS_SCHED_SERVER_PRIORITY;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    /* Reject mutually exclusive flags */
    args.a2 = 7;
    args.a4 =
        MICROS_SCHED_CONTROL_FLAG_MANAGE | MICROS_SCHED_CONTROL_FLAG_UNMANAGE;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    /* Reject quantum below min */
    args.a4 = 0;
    args.a3 = MICROS_SCHED_QUANTUM_TICKS_MIN - 1;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );

    /* Valid POLL_EVENT */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_POLL_EVENT;
    args.a1 = 0x40001000u;
    args.a2 = MICROS_SCHED_QUANTUM_EVENT_SIZE;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK
    );
    /* Reject misaligned buffer and wrong size */
    args.a1 = 0x40001004u;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    args.a1 = 0x40001000u;
    args.a2 = 16;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT
    );

    /* Valid DETACH */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_DETACH;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK
    );

    /* Valid QUERY_LOAD (5) + malformed alignment/size/trailing args */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_QUERY_LOAD;
    args.a1 = 0x40002000u;
    args.a2 = MICROS_LOAD_INFO_SIZE;
    EXPECT_TRUE(
        micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_OK
        && req.command == MICROS_SCHED_CONTROL_QUERY_LOAD
        && req.user_buffer == args.a1
        && req.user_buffer_size == MICROS_LOAD_INFO_SIZE
    );
    args.a1 = 0x40002004u;
    EXPECT_TRUE(micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a1 = 0x40002000u;
    args.a2 = 128;
    EXPECT_TRUE(micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    args.a2 = MICROS_LOAD_INFO_SIZE;
    args.a3 = 1;
    EXPECT_TRUE(micros_sched_control_decode(&args, &req) == MICROS_SYSCALL_ABI_ARGUMENT);
    return true;
}

static bool test_authority_and_policy(void)
{
    struct sched_control_fixture *f = &fixture_storage;
    struct micros_sched_quantum_event ev;

    EXPECT_TRUE(setup_fixture(f));

    /* Unauthorized callers rejected across all operations even before attach */
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->worker_a_proc, f->worker_a_ep, 8
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        !micros_sched_control_can_quiesce_target(
            &f->state, &f->objects, &f->registry, f->worker_a_proc, f->worker_b_ep
        )
        && !micros_sched_control_can_quiesce_target(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->worker_b_ep
        )
        && micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->worker_a_proc,
            f->worker_b_ep, 7, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        micros_sched_control_peek_event(
            &f->state, &f->objects, &f->registry, f->worker_a_proc, &ev
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
        && micros_sched_control_authorize_load_query(
            &f->objects, &f->registry, f->worker_a_proc
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
        && micros_sched_control_authorize_load_query(
            &f->objects, &f->registry, f->sched_proc
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_sched_control_detach(
            &f->state, &f->objects, &f->registry, f->worker_a_proc, false
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );

    /* Authorized SCHED attach + double-attach rejected */
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 4
        ) == MICROS_SYSCALL_ABI_OK
        && micros_sched_control_can_quiesce_target(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->worker_b_ep
        )
        && !micros_sched_control_can_quiesce_target(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep
        )
        && !micros_sched_control_can_quiesce_target(
            &f->state, &f->objects, &f->registry, f->worker_a_proc, f->worker_b_ep
        )
    );
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 4
        ) == MICROS_SYSCALL_ABI_STATE
    );

    /* Reject targeting SCHED itself or bootstrap launcher */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->sched_ep, 6, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->launcher_ep, 6, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );

    /* Reject stale generation endpoint */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep + (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS),
            6, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
    );

    /* Manage worker A at priority 6, quantum 25000 */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].sched_managed);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].scheduler_priority == 6);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].quantum_counter_ticks == 25000);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );

    /* Reject targeting inactive thread */
    EXPECT_TRUE(
        micros_thread_scheduler_hold(&f->objects, f->worker_b_thread)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_b_ep, 7, 25000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_STATE
    );
    return true;
}

static void set_current_thread(
    struct sched_control_fixture *f,
    struct micros_thread_handle thread
)
{
    struct micros_hart *hart = &f->objects.harts[f->hart.slot];

    hart->current_thread = thread;
    if (thread.generation == 0) {
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
    } else {
        const struct micros_thread *t = &f->objects.threads[thread.slot];

        hart->trap.primary_stack_bottom = t->kernel_stack_bottom;
        hart->trap.primary_stack_top = t->kernel_stack_top;
    }
}

static bool test_quantum_exhaustion_and_fallback(void)
{
    struct sched_control_fixture *f = &fixture_storage;
    struct micros_sched_quantum_event ev;
    bool notify = false;
    bool balance = false;
    int tick;

    EXPECT_TRUE(setup_fixture(f));
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 3
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );

    /* Unmanaged worker B running out of quantum does NOT notify SCHED */
    set_current_thread(f, f->worker_b_thread);
    f->objects.threads[f->worker_b_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        !micros_sched_control_thread_needs_quantum(
            &f->state, &f->objects, f->worker_b_thread
        )
    );

    /* Managed worker A with remaining > 0 does NOT notify SCHED */
    set_current_thread(f, f->worker_a_thread);
    EXPECT_TRUE(
        !micros_sched_control_thread_needs_quantum(
            &f->state, &f->objects, f->worker_a_thread
        )
    );

    /* Managed worker A exhausts quantum -> RTS_NO_QUANTUM + event queued */
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        micros_sched_control_thread_needs_quantum(
            &f->state, &f->objects, f->worker_a_thread
        )
    );
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(notify);
    EXPECT_TRUE(
        (f->objects.threads[f->worker_a_thread.slot].runtime_flags
            & MICROS_THREAD_RTS_NO_QUANTUM) != 0
    );
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].ready_linked);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].sched_event_queued);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );

    /* Duplicate check is a no-op */
    notify = true;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(!notify);
    EXPECT_TRUE(f->state.event_count == 1);

    /* Switch hart current_thread to SCHED, then peek + pop + renew */
    set_current_thread(f, f->sched_thread);
    EXPECT_TRUE(
        micros_sched_control_peek_event(
            &f->state, &f->objects, &f->registry, f->sched_proc, &ev
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(ev.version == MICROS_SCHED_CONTROL_VERSION);
    EXPECT_TRUE(ev.size == MICROS_SCHED_QUANTUM_EVENT_SIZE);
    EXPECT_TRUE(ev.endpoint == f->worker_a_ep);
    EXPECT_TRUE(ev.priority == 6);
    EXPECT_TRUE(ev.quantum_ticks == 20000);
    EXPECT_TRUE(ev.remaining_events == 0);
    EXPECT_TRUE(
        micros_sched_control_pop_event(
            &f->state, &f->objects, &f->registry, f->sched_proc
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].sched_event_queued);
    EXPECT_TRUE(
        micros_sched_control_peek_event(
            &f->state, &f->objects, &f->registry, f->sched_proc, &ev
        ) == MICROS_SYSCALL_ABI_STATE
    );

    /* Renew at decayed priority 7 */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 7, 20000, 0
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].runtime_flags == 0);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].ready_linked);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].scheduler_priority == 7);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks == 20000);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );

    /* Balance timer triggers every 3 ticks */
    for (tick = 1; tick <= 6; ++tick) {
        micros_sched_control_on_timer_tick(&f->state, &balance);
        EXPECT_TRUE(balance == ((tick % 3) == 0));
    }

    /* Regression (ADR-0157): exec cancels queued quantum event while preserving sched_managed. */
    set_current_thread(f, f->worker_a_thread);
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    notify = false;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
        && notify
        && f->state.event_count == 1
        && f->objects.threads[f->worker_a_thread.slot].sched_event_queued
    );
    micros_sched_control_cancel_thread_event(&f->state, &f->objects, f->worker_a_ep);
    EXPECT_TRUE(
        f->state.event_count == 0
        && !f->objects.threads[f->worker_a_thread.slot].sched_event_queued
        && f->objects.threads[f->worker_a_thread.slot].sched_managed
    );
    /* Subsequent renewal + quantum expiry re-queues cleanly without hanging. */
    set_current_thread(f, f->sched_thread);
    EXPECT_TRUE(
        micros_thread_runtime_flags_unset(
            &f->objects, f->worker_a_thread, MICROS_THREAD_RTS_NO_QUANTUM
        ) == MICROS_KERNEL_OBJECT_OK
    );

    /* Failure agreement: block worker A on NO_QUANTUM, then force_fallback detach */
    set_current_thread(f, f->worker_a_thread);
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(notify);
    /* Switch current_thread away (e.g. idle or another thread) and force fallback */
    set_current_thread(f, (struct micros_thread_handle){0, 0});
    EXPECT_TRUE(
        micros_sched_control_detach(
            &f->state, &f->objects, &f->registry, f->sched_proc, true
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(!f->state.attached);
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].sched_managed);
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].sched_event_queued);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].runtime_flags == 0);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].ready_linked);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks == 20000);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );
    return true;
}

static bool test_preempted_outgoing_quantum(void)
{
    struct sched_control_fixture *f = &fixture_storage;
    struct micros_scheduler_return_plan plan;
    bool notify = false;

    EXPECT_TRUE(setup_fixture(f));
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 8
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );

    /*
     * Simulate worker A preempted on the same tick its quantum reached 0
     * (e.g. kernel notification woke SCHED before select_user_return).
     */
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(
            &f->objects,
            f->worker_a_thread,
            MICROS_THREAD_RTS_INACTIVE
        ) == MICROS_KERNEL_OBJECT_OK
    );
    f->objects.threads[f->worker_a_thread.slot].runtime_flags =
        MICROS_THREAD_RTS_PREEMPTED;
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    set_current_thread(f, f->worker_a_thread);

    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(notify);
    EXPECT_TRUE(
        f->objects.threads[f->worker_a_thread.slot].runtime_flags
            == (MICROS_THREAD_RTS_PREEMPTED | MICROS_THREAD_RTS_NO_QUANTUM)
    );
    EXPECT_TRUE(
        micros_hart_plan_user_return(&f->objects, f->hart, &plan)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(plan.repair_preempted);
    EXPECT_TRUE(!plan.publish_current);
    EXPECT_TRUE(
        micros_hart_commit_user_return(&f->objects, &plan)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        f->objects.threads[f->worker_a_thread.slot].runtime_flags
            == MICROS_THREAD_RTS_NO_QUANTUM
    );
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].ready_linked);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );

    /*
     * Regression: managed thread exhausting its quantum on a captured IPC
     * syscall (hart->current_thread already cleared, thread blocked on
     * RTS_IPC_REPLY) still receives RTS_NO_QUANTUM and enqueues an event.
     */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_b_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_thread_runtime_flags_set(
            &f->objects,
            f->worker_b_thread,
            MICROS_THREAD_RTS_INACTIVE
        ) == MICROS_KERNEL_OBJECT_OK
    );
    f->objects.threads[f->worker_b_thread.slot].runtime_flags =
        MICROS_THREAD_RTS_IPC_REPLY;
    f->objects.threads[f->worker_b_thread.slot].remaining_counter_ticks = 0;
    set_current_thread(f, (struct micros_thread_handle){0, 0});
    notify = false;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_b_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(notify);
    EXPECT_TRUE(
        f->objects.threads[f->worker_b_thread.slot].runtime_flags
            == (MICROS_THREAD_RTS_IPC_REPLY | MICROS_THREAD_RTS_NO_QUANTUM)
    );
    EXPECT_TRUE(f->objects.threads[f->worker_b_thread.slot].sched_event_queued);
    return true;
}

static bool test_review_regressions(void)
{
    struct sched_control_fixture *f = &fixture_storage;
    struct micros_scheduler_return_plan plan;
    struct micros_sched_quantum_event ev;
    bool notify = false;
    size_t i;

    /* 1. Finding 4: attach rejects priority >= 5 and non-active endpoints */
    EXPECT_TRUE(setup_fixture(f));
    f->objects.threads[f->sched_thread.slot].scheduler_priority = 5;
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 4
        ) == MICROS_SYSCALL_ABI_STATE
    );
    f->objects.threads[f->sched_thread.slot].scheduler_priority =
        MICROS_SCHED_SERVER_PRIORITY;
    EXPECT_TRUE(
        micros_sched_control_attach(
            &f->state, &f->objects, &f->registry, f->sched_proc, f->sched_ep, 4
        ) == MICROS_SYSCALL_ABI_OK
    );

    /* Finding 4: SOURCE_ONLY -> ENDPOINT_CLOSING, RESERVED -> DEAD_ENDPOINT */
    f->registry.endpoints[f->worker_a_proc.slot].state =
        MICROS_ENDPOINT_STATE_SOURCE_ONLY;
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
    );
    f->registry.endpoints[f->worker_a_proc.slot].state =
        MICROS_ENDPOINT_STATE_RESERVED;
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
    );
    f->registry.endpoints[f->worker_a_proc.slot].state =
        MICROS_ENDPOINT_STATE_ACTIVE;

    /* 2. Finding 2: set_policy removes stale queued event and preserves others */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 6, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_b_ep, 7, 20000, MICROS_SCHED_CONTROL_FLAG_MANAGE
        ) == MICROS_SYSCALL_ABI_OK
    );
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK && notify
    );
    f->objects.threads[f->worker_b_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_b_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK && notify
    );
    EXPECT_TRUE(f->state.event_count == 2);
    /* Installing policy on A purges A's queued event, leaving only B's event */
    EXPECT_TRUE(
        micros_sched_control_set_policy(
            &f->state, &f->objects, &f->registry, f->sched_proc,
            f->worker_a_ep, 5, 20000, 0
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(!f->objects.threads[f->worker_a_thread.slot].sched_event_queued);
    EXPECT_TRUE(f->state.event_count == 1);
    EXPECT_TRUE(
        micros_sched_control_peek_event(
            &f->state, &f->objects, &f->registry, f->sched_proc, &ev
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(ev.endpoint == f->worker_b_ep);
    EXPECT_TRUE(ev.remaining_events == 0);
    EXPECT_TRUE(
        micros_sched_control_pop_event(
            &f->state, &f->objects, &f->registry, f->sched_proc
        ) == MICROS_SYSCALL_ABI_OK
    );

    /* 3. Finding 3: ring compaction evicts dead/stale events when full */
    for (i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        f->state.events[i].version = MICROS_SCHED_CONTROL_VERSION;
        f->state.events[i].size = MICROS_SCHED_QUANTUM_EVENT_SIZE;
        /* Stale generation endpoint not matching any live process */
        f->state.events[i].endpoint =
            (UINT32_C(99) << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)i;
    }
    f->state.event_head = 5;
    f->state.event_count = MICROS_PROCESS_CAPACITY;
    f->objects.threads[f->worker_a_thread.slot].remaining_counter_ticks = 0;
    EXPECT_TRUE(
        micros_sched_control_prepare_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread
        )
    );
    EXPECT_TRUE(f->state.event_count == 0);
    EXPECT_TRUE(
        micros_sched_control_on_thread_quantum(
            &f->state, &f->objects, f->worker_a_thread, &notify
        ) == MICROS_SYSCALL_ABI_OK && notify
    );
    EXPECT_TRUE(f->state.event_count == 1);

    /* 4. Finding 5: detach while current_thread has RTS_NO_QUANTUM */
    set_current_thread(f, f->worker_a_thread);
    EXPECT_TRUE(
        f->objects.threads[f->worker_a_thread.slot].runtime_flags
            == MICROS_THREAD_RTS_NO_QUANTUM
    );
    EXPECT_TRUE(
        micros_sched_control_detach(
            &f->state, &f->objects, &f->registry, f->sched_proc, true
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(!f->state.attached);
    EXPECT_TRUE(
        f->objects.threads[f->worker_a_thread.slot].runtime_flags
            == MICROS_THREAD_RTS_PREEMPTED
    );
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(
        micros_hart_plan_user_return(&f->objects, f->hart, &plan)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(plan.repair_preempted);
    EXPECT_TRUE(plan.publish_current);
    EXPECT_TRUE(
        micros_hart_commit_user_return(&f->objects, &plan)
            == MICROS_KERNEL_OBJECT_OK
    );
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].runtime_flags == 0);
    EXPECT_TRUE(f->objects.threads[f->worker_a_thread.slot].ready_linked);
    EXPECT_TRUE(
        micros_scheduler_core_validate(&f->objects) == MICROS_KERNEL_OBJECT_OK
    );
    return true;
}

int main(void)
{
    if (
        !test_decode()
        || !test_authority_and_policy()
        || !test_quantum_exhaustion_and_fallback()
        || !test_preempted_outgoing_quantum()
        || !test_review_regressions()
    ) {
        return 1;
    }
    return 0;
}
