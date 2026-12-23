#include "tests/qemu/vm_server_internal.h"
#include "micros/vm_dynamic.h"
#include "servers/vm/vm_dynamic_runtime.h"
#ifdef MICROS_BUILD_MFS_ROOT
#include "servers/vm/vm_file_runtime.h"
#endif

void micros_service_main(void)
{
    struct vm_server_context *context = vm_server_context_get();
#ifdef MICROS_BUILD_MFS_ROOT
    struct vm_file_pending file = {0};
#endif

    vm_dynamic_runtime_init();

    if (
        context->vm_data != UINT64_C(0x564d44415441564d)
        || !vm_server_validate_configuration()
        || vm_state_initialize(
            &context->vm_state,
            &micros_vm_boot_info,
            VM_HANDOFF_TEST_VM_SERVICE_ID,
            micros_bootstrap_service_config.self_endpoint,
            micros_bootstrap_service_config.service_count
        ) != VM_CORE_OK
    ) {
        __builtin_trap();
    }
#ifdef MICROS_VM_READY_EARLY
    if (!vm_server_send_ready()) {
        __builtin_trap();
    }
    __builtin_trap();
#endif
    if (!vm_server_complete_handoff()) {
        __builtin_trap();
    }
    if (!vm_server_configure_control(context)) {
        __builtin_trap();
    }
#ifdef MICROS_VM_SELF_FAULT_RUNNING
    micros_vm_trigger_self_fault();
#endif
    if (!vm_server_send_ready()) {
        __builtin_trap();
    }
#ifdef VM_TTY_HANDOFF_TEST
    if (!vm_server_map_tty_uart(context)) {
        __builtin_trap();
    }
#elif defined(MICROS_VM_SCRATCH_PREEMPTION_TEST)
    vm_server_run_scratch_preemption(context);
#elif !defined(MICROS_PM_SERVICE_TEST) && !defined(MICROS_RS_SERVICE_TEST) \
    && !defined(MICROS_BLK_SERVICE_TEST) && !defined(MICROS_MFS_SERVICE_TEST)
    if (!vm_server_serve_probe(context)) {
        __builtin_trap();
    }
#endif
#ifdef MICROS_VM_SELF_FAULT_SEALED
    micros_vm_trigger_self_fault();
#endif
    for (;;) {
        struct ipc_message message;

        vm_server_clear_bytes(&message, sizeof(message));
        if (
            micros_runtime_receive(ENDPOINT_ANY, &message)
                != SYSCALL_ABI_OK
        ) {
            __builtin_trap();
        }
        if (message.type == IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t events = vm_server_read_u64_le(message.payload);
            if (
                context->control_mode != VM_SERVER_CONTROL_READY
                || message.source != ENDPOINT_NONE
                || events != KERNEL_EVENT_VM_PAGEFAULT
                || !vm_dynamic_runtime_drain_faults(&context->control)
            ) {
                __builtin_trap();
            }
            continue;
        }
        if (
            message.type == VM_MESSAGE_MMAP
            || message.type == VM_MESSAGE_MUNMAP
            || message.type == VM_MESSAGE_MPROTECT
            || message.type == VM_MESSAGE_POPULATE_PAGE
            || message.type == VM_MESSAGE_MSYNC_CHECK
            || message.type == VM_MESSAGE_AUTHORIZE_SHARED
            || message.type == VM_MESSAGE_MLOCK
            || message.type == VM_MESSAGE_MUNLOCK
            || message.type == VM_MESSAGE_MLOCKALL
            || message.type == VM_MESSAGE_MUNLOCKALL
            || message.type == VM_MESSAGE_QUERY_STATS
            || message.type == VM_MESSAGE_QUERY_MAPS
            || message.type == VM_MESSAGE_ASLR_CTL
            || message.type == VM_MESSAGE_SWAP_CTL
            || message.type == VM_MESSAGE_PCACHE
        ) {
            if (
                context->control_mode != VM_SERVER_CONTROL_READY
                || !vm_dynamic_runtime_serve_user(&context->control, &message)
            ) {
                __builtin_trap();
            }
            continue;
        }
#ifdef MICROS_BUILD_MFS_ROOT
        if (message.type == VM_FILE_MESSAGE_CONTROL) {
            if (!vm_file_serve(&context->control, &file, &message)) {
                __builtin_trap();
            }
            continue;
        }
#endif
#ifdef MICROS_PM_SERVICE_TEST
        if (!pm_test_serve_request(context, &message)) {
            __builtin_trap();
        }
#elif defined(VM_TTY_HANDOFF_TEST)
        if (!vm_server_serve_control(context, &message)) {
            __builtin_trap();
        }
#else
        if (
            context->control_mode == VM_SERVER_CONTROL_READY
            && !vm_server_serve_control(context, &message)
        ) {
            __builtin_trap();
        }
#endif
    }
}
