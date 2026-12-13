#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <string.h>
#include <sys/ptrace.h>

_Static_assert(
    sizeof(struct ptrace_regs) == sizeof(struct micros_user_context),
    "ptrace_regs must match micros_user_context ABI"
);

long ptrace(int request, pid_t pid, void *addr, void *data)
{
    struct micros_application_pm_result res = {0};
    struct micros_user_context regs;
    uint64_t word_out = 0;
    uint64_t wire_pid = 0;
    uint64_t wire_addr = 0;
    uint64_t wire_data = 0;
    struct micros_user_context *regs_ptr = NULL;
    enum micros_application_client_error err;

    if (request < PTRACE_TRACEME || request > PTRACE_GETEVENTMSG) {
        return micros_posix_set_errno(EINVAL);
    }
    if (request == PTRACE_TRACEME) {
        wire_pid = 0;
    } else {
        if (pid <= 0) {
            return micros_posix_set_errno(ESRCH);
        }
        wire_pid = (uint64_t)pid;
    }
    if (request == PTRACE_PEEKDATA || request == PTRACE_PEEKTEXT) {
        wire_addr = (uint64_t)(uintptr_t)addr;
        if (wire_addr == 0) {
            return micros_posix_set_errno(EIO);
        }
    } else if (request == PTRACE_POKEDATA || request == PTRACE_POKETEXT) {
        wire_addr = (uint64_t)(uintptr_t)addr;
        wire_data = (uint64_t)(uintptr_t)data;
        if (wire_addr == 0) {
            return micros_posix_set_errno(EIO);
        }
    } else if (
        request == PTRACE_CONT
        || request == PTRACE_DETACH
        || request == PTRACE_SYSCALL
    ) {
        wire_data = (uint64_t)(uintptr_t)data;
        if (wire_data > MICROS_SIGNAL_MAX) {
            return micros_posix_set_errno(EIO);
        }
    } else if (request == PTRACE_SETOPTIONS) {
        wire_data = (uint64_t)(uintptr_t)data;
    } else if (request == PTRACE_GETEVENTMSG) {
        if (data == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
    } else if (request == PTRACE_GETREGS || request == PTRACE_SETREGS) {
        if (data == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (request == PTRACE_SETREGS) {
            memcpy(&regs, data, sizeof(regs));
        } else {
            memset(&regs, 0, sizeof(regs));
        }
        regs_ptr = &regs;
    }

    err = micros_application_ptrace(
        (uint32_t)request, wire_pid, wire_addr, wire_data, regs_ptr, &word_out, &res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_PM_RESULT_STATE) {
            return micros_posix_set_errno(ESRCH);
        }
        return micros_posix_fail_pm(err, res.result);
    }
    if (request == PTRACE_GETREGS) {
        memcpy(data, &regs, sizeof(regs));
        return 0;
    }
    if (request == PTRACE_GETEVENTMSG) {
        unsigned long ev = (unsigned long)word_out;

        memcpy(data, &ev, sizeof(ev));
        return 0;
    }
    if (request == PTRACE_PEEKDATA || request == PTRACE_PEEKTEXT) {
        errno = 0;
        return (long)word_out;
    }
    return 0;
}
