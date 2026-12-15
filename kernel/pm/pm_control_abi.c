#include "kernel/pm/pm_control_internal.h"
#include "micros/spawn.h"

#include <stddef.h>
#include <stdint.h>

static enum micros_syscall_abi_result decode_reservation_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    if (arguments->a0 == MICROS_PM_CONTROL_RESERVE) {
        if (
            arguments->a1 % 8 != 0
            || arguments->a2 != MICROS_PM_RESERVATION_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_RESERVE;
        candidate->output_address = arguments->a1;
    } else {
        if (
            arguments->a1 == 0
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_ABORT_RESERVED;
        candidate->transaction = arguments->a1;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_execution_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    if (arguments->a0 == MICROS_PM_CONTROL_PREPARE_EXECUTION) {
        if (
            arguments->a4 % 8 != 0
            || arguments->a5 != MICROS_PM_PREPARED_SIZE
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_PREPARE_EXECUTION;
        candidate->transaction = arguments->a1;
        candidate->load_token = arguments->a2;
        candidate->mapping_generation = arguments->a3;
        candidate->output_address = arguments->a4;
    } else if (arguments->a0 == MICROS_PM_CONTROL_PREPARE_FORK) {
        if (
            arguments->a4 > UINT32_MAX
            || arguments->a4 == MICROS_ENDPOINT_NONE
            || arguments->a4 == MICROS_ENDPOINT_ANY
            || arguments->a5 == 0
            || arguments->a6 == 0
            || arguments->a6 % 8 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_PREPARE_FORK;
        candidate->transaction = arguments->a1;
        candidate->load_token = arguments->a2;
        candidate->mapping_generation = arguments->a3;
        candidate->endpoint = (uint32_t)arguments->a4;
        candidate->child_pid = arguments->a5;
        candidate->output_address = arguments->a6;
    } else {
        if (arguments->a5 != 0 || arguments->a6 != 0) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = (uint32_t)arguments->a0;
        candidate->transaction = arguments->a1;
        candidate->load_token = arguments->a2;
        candidate->mapping_generation = arguments->a3;
        candidate->prepared_token = arguments->a4;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_exit_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    if (arguments->a0 == MICROS_PM_CONTROL_EXIT_BEGIN) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a2 % 8 != 0
            || arguments->a3 != MICROS_PM_EXIT_BEGIN_SIZE
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_EXIT_BEGIN;
        candidate->endpoint = (uint32_t)arguments->a1;
        candidate->output_address = arguments->a2;
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_EXIT_DETACH
    ) {
        if (
            arguments->a2 > UINT32_MAX
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_EXIT_DETACH;
        candidate->transaction = arguments->a1;
        candidate->endpoint = (uint32_t)arguments->a2;
    } else if (arguments->a0 == MICROS_PM_CONTROL_FAULT_DEQUEUE) {
        if (
            arguments->a1 == 0
            || arguments->a1 % 8 != 0
            || arguments->a2 != MICROS_PM_FAULT_EXIT_INFO_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command = MICROS_PM_CONTROL_FAULT_DEQUEUE;
        candidate->output_address = arguments->a1;
    } else {
        if (
            arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->command =
            MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS;
        candidate->transaction = arguments->a1;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_exec_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    bool is_finish = arguments->a0 == MICROS_PM_CONTROL_EXEC_FINISH;

    if (
        arguments->a1 > UINT32_MAX
        || arguments->a1 == MICROS_ENDPOINT_NONE
        || arguments->a1 == MICROS_ENDPOINT_ANY
        || arguments->a2 == 0
        || arguments->a3 == 0
        || arguments->a4 == 0
        || (is_finish ? arguments->a5 > 1 : arguments->a5 != 0)
        || arguments->a6 != 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    candidate->command = (uint32_t)arguments->a0;
    candidate->endpoint = (uint32_t)arguments->a1;
    candidate->transaction = arguments->a2;
    candidate->load_token = arguments->a3;
    candidate->mapping_generation = arguments->a4;
    if (is_finish) {
        candidate->signal_stop = (uint32_t)arguments->a5;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_signal_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    if (
        arguments->a1 > UINT32_MAX
        || arguments->a1 == MICROS_ENDPOINT_NONE
        || arguments->a1 == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    candidate->command = (uint32_t)arguments->a0;
    candidate->endpoint = (uint32_t)arguments->a1;
    if (arguments->a0 == MICROS_PM_CONTROL_SIGNAL_STAGE) {
        uint32_t signo = (uint32_t)(arguments->a2 & UINT64_C(0xff));
        int32_t si_code = (int32_t)(int8_t)((arguments->a2 >> 8) & UINT64_C(0xff));
        uint32_t si_pid = (uint32_t)((arguments->a2 >> 16) & UINT64_C(0xffff));
        uint32_t flags = (uint32_t)((arguments->a2 >> 32) & UINT64_C(0xff));
        uint32_t si_uid = (uint32_t)((arguments->a2 >> 40) & UINT64_C(0xffffff));

        if (
            !micros_signal_is_valid(signo)
            || !micros_si_code_is_valid(si_code)
            || (flags & ~MICROS_SA_DEFINED_MASK) != 0
            || arguments->a3 == 0
            || (arguments->a3 % 2) != 0
            || arguments->a4 == 0
            || (arguments->a4 % 2) != 0
            || (arguments->a5 & ~MICROS_SIGNAL_ALL_MASK) != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->signal_signo = signo;
        candidate->signal_flags = flags;
        candidate->signal_handler_pc = arguments->a3;
        candidate->signal_restorer_pc = arguments->a4;
        candidate->signal_saved_mask = arguments->a5;
        candidate->signal_si_code = si_code;
        candidate->signal_si_pid = si_pid;
        candidate->signal_si_uid = si_uid;
        candidate->signal_si_value = arguments->a6;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SIGNAL_RETURN) {
        if (
            arguments->a2 == 0
            || (arguments->a2 % 16) != 0
            || arguments->a3 == 0
            || (arguments->a3 % 8) != 0
            || arguments->a4 != MICROS_PM_SIGNAL_RETURN_SIZE
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->signal_frame_sp = arguments->a2;
        candidate->output_address = arguments->a3;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SIGNAL_STOP) {
        if (
            arguments->a2 > 1
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->signal_stop = (uint32_t)arguments->a2;
    } else {
        if (
            arguments->a2 == 0
            || (arguments->a2 % 8) != 0
            || arguments->a3 != MICROS_PM_EXIT_BEGIN_SIZE
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->output_address = arguments->a2;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_timer_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    candidate->command = (uint32_t)arguments->a0;
    if (arguments->a0 == MICROS_PM_CONTROL_CLOCK_READ) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a1 == MICROS_ENDPOINT_NONE
            || arguments->a1 == MICROS_ENDPOINT_ANY
            || arguments->a2 == 0
            || (arguments->a2 % 8) != 0
            || arguments->a3 != MICROS_PM_CLOCK_INFO_SIZE
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->endpoint = (uint32_t)arguments->a1;
        candidate->output_address = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (
        arguments->a2 != 0
        || arguments->a3 != 0
        || arguments->a4 != 0
        || arguments->a5 != 0
        || arguments->a6 != 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    candidate->timer_deadline_ns = arguments->a1;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result decode_trace_command(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *candidate
)
{
    if (
        arguments->a1 > UINT32_MAX
        || arguments->a1 == MICROS_ENDPOINT_NONE
        || arguments->a1 == MICROS_ENDPOINT_ANY
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    candidate->command = (uint32_t)arguments->a0;
    candidate->endpoint = (uint32_t)arguments->a1;
    if (arguments->a0 == MICROS_PM_CONTROL_RUSAGE_READ) {
        if (
            arguments->a2 == 0
            || (arguments->a2 % 8) != 0
            || arguments->a3 != MICROS_PM_RUSAGE_SNAPSHOT_SIZE
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->output_address = arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (arguments->a0 == MICROS_PM_CONTROL_TRACE_REGS) {
        if (
            arguments->a2 > 1
            || arguments->a3 == 0
            || (arguments->a3 % 8) != 0
            || arguments->a4 != sizeof(struct micros_user_context)
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->trace_write = (uint32_t)arguments->a2;
        candidate->output_address = arguments->a3;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (arguments->a0 == MICROS_PM_CONTROL_TRACE_MEM) {
        if (
            arguments->a2 > MICROS_PM_TRACE_MEM_WRITE_TEXT
            || arguments->a3 == 0
            || arguments->a4 == 0
            || arguments->a5 == 0
            || arguments->a5 > MICROS_PM_TRACE_MEM_MAX
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->trace_write = (uint32_t)arguments->a2;
        candidate->trace_address = arguments->a3;
        candidate->output_address = arguments->a4;
        candidate->trace_length = (uint32_t)arguments->a5;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (arguments->a0 == MICROS_PM_CONTROL_TRACE_SYSCALL) {
        if (
            arguments->a2 > 1
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate->trace_write = (uint32_t)arguments->a2;
        return MICROS_SYSCALL_ABI_OK;
    }
    if (
        arguments->a2 != 0
        || arguments->a3 != 0
        || arguments->a4 != 0
        || arguments->a5 != 0
        || arguments->a6 != 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_abi_result micros_pm_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *request
)
{
    struct micros_pm_control_request candidate;
    enum micros_syscall_abi_result result;

    if (
        arguments == NULL
        || request == NULL
        || !micros_pm_control_pointer_is_aligned(
            arguments,
            _Alignof(struct micros_syscall_arguments)
        )
        || !micros_pm_control_pointer_is_aligned(
            request,
            _Alignof(struct micros_pm_control_request)
        )
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    micros_pm_control_clear_bytes(&candidate, sizeof(candidate));
    candidate.endpoint = MICROS_ENDPOINT_NONE;
    if (arguments->a7 != MICROS_SYSCALL_ABI_PM_CONTROL) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        arguments->a0 == MICROS_PM_CONTROL_RESERVE
        || arguments->a0 == MICROS_PM_CONTROL_ABORT_RESERVED
    ) {
        result = decode_reservation_command(
            arguments,
            &candidate
        );
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_PREPARE_EXECUTION
        || arguments->a0 == MICROS_PM_CONTROL_PREPARE_FORK
        || arguments->a0 == MICROS_PM_CONTROL_ACTIVATE
        || arguments->a0 == MICROS_PM_CONTROL_ABORT_PREPARED
    ) {
        result = decode_execution_command(
            arguments,
            &candidate
        );
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_EXIT_BEGIN
        || arguments->a0 == MICROS_PM_CONTROL_EXIT_DETACH
        || arguments->a0
            == MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS
        || arguments->a0 == MICROS_PM_CONTROL_FAULT_DEQUEUE
    ) {
        result = decode_exit_command(arguments, &candidate);
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_EXEC_BEGIN
        || arguments->a0 == MICROS_PM_CONTROL_EXEC_FINISH
    ) {
        result = decode_exec_command(arguments, &candidate);
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_SIGNAL_STAGE
        || arguments->a0 == MICROS_PM_CONTROL_SIGNAL_RETURN
        || arguments->a0 == MICROS_PM_CONTROL_SIGNAL_STOP
        || arguments->a0 == MICROS_PM_CONTROL_KILL_BEGIN
    ) {
        result = decode_signal_command(arguments, &candidate);
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_CLOCK_READ
        || arguments->a0 == MICROS_PM_CONTROL_TIMER_ARM
    ) {
        result = decode_timer_command(arguments, &candidate);
    } else if (
        arguments->a0 == MICROS_PM_CONTROL_RUSAGE_READ
        || arguments->a0 == MICROS_PM_CONTROL_TRACE_REGS
        || arguments->a0 == MICROS_PM_CONTROL_TRACE_MEM
        || arguments->a0 == MICROS_PM_CONTROL_TRACE_RESUME
        || arguments->a0 == MICROS_PM_CONTROL_TRACE_SYSCALL
    ) {
        result = decode_trace_command(arguments, &candidate);
    } else if (arguments->a0 == MICROS_PM_CONTROL_SHUTDOWN) {
        if (
            (arguments->a1 != MICROS_PM_SHUTDOWN_POWEROFF
                && arguments->a1 != MICROS_PM_SHUTDOWN_REBOOT
                && arguments->a1 != MICROS_PM_SHUTDOWN_HALT)
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_SHUTDOWN;
        candidate.shutdown_mode = (uint32_t)arguments->a1;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_QUERY_LOAD) {
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_load_info)) != 0
            || arguments->a2 != MICROS_LOAD_INFO_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_QUERY_LOAD;
        candidate.output_address = arguments->a1;
        candidate.trace_length = (uint32_t)arguments->a2;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SYSTEM_SNAPSHOT) {
        if (
            arguments->a1 == 0
            || (arguments->a1 % _Alignof(struct micros_kernel_system_snapshot)) != 0
            || arguments->a2 != MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_SYSTEM_SNAPSHOT;
        candidate.output_address = arguments->a1;
        candidate.trace_length = (uint32_t)arguments->a2;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SET_PRIORITY) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a1 == MICROS_ENDPOINT_NONE
            || arguments->a1 == MICROS_ENDPOINT_ANY
            || arguments->a2 < MICROS_APPLICATION_PRIORITY_MIN
            || arguments->a2 > MICROS_APPLICATION_PRIORITY_MAX
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_SET_PRIORITY;
        candidate.endpoint = (uint32_t)arguments->a1;
        candidate.priority = (uint32_t)arguments->a2;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SET_AFFINITY) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a1 == MICROS_ENDPOINT_NONE
            || arguments->a1 == MICROS_ENDPOINT_ANY
            || arguments->a2 == 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_SET_AFFINITY;
        candidate.endpoint = (uint32_t)arguments->a1;
        candidate.affinity_mask = arguments->a2;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_GET_AFFINITY) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a1 == MICROS_ENDPOINT_NONE
            || arguments->a1 == MICROS_ENDPOINT_ANY
            || arguments->a2 != 0
            || arguments->a3 != 0
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_GET_AFFINITY;
        candidate.endpoint = (uint32_t)arguments->a1;
        result = MICROS_SYSCALL_ABI_OK;
    } else if (arguments->a0 == MICROS_PM_CONTROL_SERVICE_REINCARNATE) {
        if (
            arguments->a1 > UINT32_MAX
            || arguments->a1 == MICROS_ENDPOINT_NONE
            || arguments->a1 == MICROS_ENDPOINT_ANY
            || arguments->a2 == 0
            || (arguments->a2 % 8) != 0
            || arguments->a3 != MICROS_PM_REINCARNATE_RESULT_SIZE
            || arguments->a4 != 0
            || arguments->a5 != 0
            || arguments->a6 != 0
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        candidate.command = MICROS_PM_CONTROL_SERVICE_REINCARNATE;
        candidate.endpoint = (uint32_t)arguments->a1;
        candidate.output_address = arguments->a2;
        result = MICROS_SYSCALL_ABI_OK;
    } else {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (result != MICROS_SYSCALL_ABI_OK) {
        return result;
    }
    micros_pm_control_copy_bytes(
        request,
        &candidate,
        sizeof(candidate)
    );
    return MICROS_SYSCALL_ABI_OK;
}
