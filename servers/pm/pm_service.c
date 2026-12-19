#include "servers/pm/pm_service_internal.h"
#include "servers/pm/pm_internal.h"
#include "micros/bootstrap.h"

static uint64_t pm_read_event_mask(const uint8_t payload[48])
{
    uint64_t mask = 0;

    for (size_t i = 0; i < 8; ++i) {
        mask |= (uint64_t)payload[i] << (i * 8);
    }
    return mask;
}

static bool pm_service_send_ready(void)
{
    struct micros_ipc_message message;

    pm_service_clear_bytes(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    pm_service_write_u32_le(
        &message.payload[0],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    pm_service_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    pm_service_write_u32_le(
        &message.payload[8],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    pm_service_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    if (
        micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return (
        message.source
            == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && pm_service_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && pm_service_read_u32_le(&message.payload[4])
            == micros_bootstrap_service_config.service_id
        && pm_service_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && pm_service_read_u32_le(&message.payload[12]) == 0
        && pm_service_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && pm_common_bytes_are_zero(
            &message.payload[20],
            sizeof(message.payload) - 20
        )
    );
}

#ifdef MICROS_VM_SCRATCH_PREEMPTION_TEST
static _Noreturn void pm_service_run_scratch_preemption_test(
    const struct micros_ipc_message *request
)
{
    struct pm_reservation_result reservation;
    struct micros_ipc_message reply;
    struct micros_ipc_message blocked;
    micros_endpoint_t driver_endpoint =
        micros_bootstrap_service_config.services[
            MICROS_VM_SCRATCH_PREEMPTION_DRIVER_SERVICE_ID - 1
        ].endpoint;

    pm_service_clear_bytes(&reservation, sizeof(reservation));
    pm_service_clear_bytes(&reply, sizeof(reply));
    pm_service_clear_bytes(&blocked, sizeof(blocked));
    if (
        request == NULL
        || request->source != driver_endpoint
        || request->type != VM_SCRATCH_PREEMPTION_RESERVE
        || request->reply_token == 0
        || pm_service_read_u32_le(&request->payload[0])
            != VM_SCRATCH_PREEMPTION_VERSION
        || !pm_common_bytes_are_zero(
            &request->payload[4],
            sizeof(request->payload) - 4
        )
        || pm_control_reserve(&reservation)
            != MICROS_SYSCALL_ABI_OK
        || reservation.version != PM_RESERVATION_VERSION
        || reservation.size != PM_RESERVATION_SIZE
        || reservation.transaction == 0
        || reservation.reserved[0] != 0
        || reservation.reserved[1] != 0
    ) {
        __builtin_trap();
    }
    reply.type = VM_SCRATCH_PREEMPTION_RESERVATION;
    pm_service_write_u32_le(
        &reply.payload[0],
        VM_SCRATCH_PREEMPTION_VERSION
    );
    pm_service_write_u64_le(
        &reply.payload[8],
        reservation.transaction
    );
    if (
        micros_runtime_reply(request->reply_token, &reply)
            != MICROS_SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    micros_vm_scratch_preemption_peer_hold(
        VM_SCRATCH_PREEMPTION_PEER_HOLD_MAGIC
    );
    micros_vm_scratch_preemption_peer_run(
        VM_SCRATCH_PREEMPTION_PEER_RUN_MAGIC
    );
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &blocked)
            != MICROS_SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    __builtin_trap();
}
#endif

static void pm_drain_fault_exits(struct pm_service_context *context)
{
    if (context->coordinator_mode != PM_SERVICE_COORDINATOR_READY) {
        __builtin_trap();
    }
    for (;;) {
        struct pm_fault_exit_info info;
        micros_runtime_result_t status;
        enum pm_coordinator_error fault_error;

        pm_service_clear_bytes(&info, sizeof(info));
        status = pm_control_fault_dequeue(&info);
        if (status == MICROS_SYSCALL_ABI_STATE) {
            return;
        }
        if (
            status != MICROS_SYSCALL_ABI_OK
            || info.version != PM_FAULT_EXIT_INFO_VERSION
            || info.size != PM_FAULT_EXIT_INFO_SIZE
            || info.reserved[0] != 0
            || info.reserved[1] != 0
        ) {
            __builtin_trap();
        }
        fault_error = pm_coordinator_fault_exit(
            &context->coordinator, pm_service_backend_get(), context,
            info.endpoint, (int32_t)info.cause
        );
        if (fault_error != PM_COORDINATOR_OK) {
            __builtin_trap();
        }
    }
}

void micros_service_main(void)
{
    struct pm_service_context *context = pm_service_context_get();
    struct micros_ipc_message message;

    if (
        context->pm_service_data != UINT64_C(0x504d534552564943)
        || !pm_service_validate_configuration()
        || pm_table_initialize(&context->process_table)
            != PM_MODEL_OK
    ) {
        __builtin_trap();
    }
    pm_service_configure_coordinator(context);
#ifdef MICROS_PM_SERVICE_TEST
    pm_service_record_initial_table(&context->process_table);
#endif
    if (!pm_service_send_ready()) {
        __builtin_trap();
    }
    pm_service_clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(MICROS_ENDPOINT_ANY, &message)
            != MICROS_SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    for (;;) {
        if (message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t events = pm_read_event_mask(message.payload);
            if (message.source == MICROS_ENDPOINT_NONE) {
                if (
                    events == 0
                    || (events & ~(MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED
                                   | MICROS_KERNEL_EVENT_PM_FAULT_EXIT
                                   | MICROS_KERNEL_EVENT_PM_TIMER)) != 0
                ) {
                    __builtin_trap();
                }
                if ((events & MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED) != 0) {
#ifdef MICROS_PM_SERVICE_TEST
                    if (!pm_service_matches_initial_table(&context->process_table)) {
                        __builtin_trap();
                    }
#endif
                    if (
                        pm_enable_runtime(&context->process_table, &message)
                            != PM_MODEL_OK
                    ) {
                        __builtin_trap();
                    }
#ifdef MICROS_PM_SERVICE_TEST
                    pm_service_run_self_test(context);
#endif
#if defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_INIT_SHELL)
                    if (
                        context->coordinator_mode == PM_SERVICE_COORDINATOR_READY
                        && (
                            pm_coordinator_sync_clock(
                                &context->coordinator, pm_service_backend_get(), context
                            ) != PM_COORDINATOR_OK
                            || pm_coordinator_register_core_services(
                                &context->coordinator, pm_service_backend_get(), context
                            ) != PM_COORDINATOR_OK
                        )
                    ) {
                        __builtin_trap();
                    }
#endif
#ifdef MICROS_BUILD_ELF_SPAWN_TEST
                    pm_service_start_elf_spawn_init(context);
#endif
#ifdef MICROS_BUILD_INIT_SHELL
                    pm_service_start_production_init(context);
#endif
                }
                if ((events & MICROS_KERNEL_EVENT_PM_FAULT_EXIT) != 0) {
                    pm_drain_fault_exits(context);
                }
                if ((events & MICROS_KERNEL_EVENT_PM_TIMER) != 0) {
                    if (
                        context->coordinator_mode == PM_SERVICE_COORDINATOR_READY
                        && pm_coordinator_timer_tick(
                            &context->coordinator, pm_service_backend_get(), context
                        ) != PM_COORDINATOR_OK
                    ) {
                        __builtin_trap();
                    }
                }
            } else if (
                context->coordinator_mode == PM_SERVICE_COORDINATOR_READY
                && message.source == context->coordinator.bindings.vfs
            ) {
                if (
                    pm_coordinator_vfs_notification(
                        &context->coordinator, pm_service_backend_get(), context, events
                    ) != PM_COORDINATOR_OK
                ) {
                    __builtin_trap();
                }
            } else if (
                context->coordinator_mode == PM_SERVICE_COORDINATOR_READY
                && context->coordinator.bindings.rs != 0U
                && message.source == context->coordinator.bindings.rs
            ) {
                /* RS dependency notifications (UP/RESTART/DOWN/FAILED) are observational for PM. */
            } else {
                __builtin_trap();
            }
            pm_service_clear_bytes(&message, sizeof(message));
            if (
                micros_runtime_receive(
                    MICROS_ENDPOINT_ANY,
                    &message
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                __builtin_trap();
            }
        } else {
#ifdef MICROS_VM_SCRATCH_PREEMPTION_TEST
            pm_service_run_scratch_preemption_test(&message);
#else
            struct micros_ipc_message reply;
            uint64_t reply_token = message.reply_token;

            enum pm_coordinator_response_kind kind =
                pm_service_serve_request(context, &message, &reply);
            pm_service_clear_bytes(&message, sizeof(message));
            if (kind == PM_COORDINATOR_RESPONSE_REPLY) {
                micros_runtime_result_t rr = micros_runtime_reply_receive(
                    reply_token,
                    &reply,
                    MICROS_ENDPOINT_ANY,
                    &message
                );

                if (rr == MICROS_SYSCALL_ABI_REPLY_TOKEN) {
                    rr = micros_runtime_receive(MICROS_ENDPOINT_ANY, &message);
                }
                if (rr != MICROS_SYSCALL_ABI_OK) {
                    __builtin_trap();
                }
            } else if (
                kind == PM_COORDINATOR_RESPONSE_PARENT_LOST
                || kind == PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED
                || kind == PM_COORDINATOR_RESPONSE_WAIT_BLOCKED
                || kind == PM_COORDINATOR_RESPONSE_WAIT_REPLY_COMPLETED
                || kind == PM_COORDINATOR_RESPONSE_EXEC_COMMITTED
                || kind == PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED
                || kind == PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING
            ) {
                if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &message)
                    != MICROS_SYSCALL_ABI_OK) {
                    __builtin_trap();
                }
            } else {
                __builtin_trap();
            }
#endif
        }
    }
}
