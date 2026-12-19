#include "servers/pm/pm_internal.h"

#include "micros/grant.h"
#include "micros/spawn.h"

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static bool result_is_defined(enum micros_pm_result result)
{
    return (
        result >= MICROS_PM_RESULT_SANDBOX
        && result <= MICROS_PM_RESULT_OK
    );
}

static bool exit_kind_is_defined(enum micros_pm_exit_kind kind)
{
    return (
        kind == MICROS_PM_EXIT_NONE
        || kind == MICROS_PM_EXIT_NORMAL
        || kind == MICROS_PM_EXIT_FAULT
        || kind == MICROS_PM_EXIT_SIGNALED
        || kind == MICROS_PM_EXIT_STOPPED
        || kind == MICROS_PM_EXIT_CONTINUED
    );
}

enum micros_pm_protocol_status micros_pm_decode_request(
    const struct micros_ipc_message *message,
    struct micros_pm_request *request
)
{
    struct micros_pm_request decoded;
    uint32_t version;
    uint32_t flags;

    if (message == NULL || request == NULL) {
        return MICROS_PM_PROTOCOL_INVARIANT;
    }
    if (
        message->type != MICROS_PM_MESSAGE_EXIT
        && message->type != MICROS_PM_MESSAGE_WAIT
        && message->type != MICROS_PM_MESSAGE_SPAWN
        && message->type != MICROS_PM_MESSAGE_PROCESS_LIST
        && message->type != MICROS_PM_MESSAGE_EXEC
        && message->type != MICROS_PM_MESSAGE_FORK
        && message->type != MICROS_PM_MESSAGE_KILL
        && message->type != MICROS_PM_MESSAGE_SIGACTION
        && message->type != MICROS_PM_MESSAGE_SIGPROCMASK
        && message->type != MICROS_PM_MESSAGE_SIGSUSPEND
        && message->type != MICROS_PM_MESSAGE_SIGRETURN
        && message->type != MICROS_PM_MESSAGE_SETPGID
        && message->type != MICROS_PM_MESSAGE_GETPGID
        && message->type != MICROS_PM_MESSAGE_SETSID
        && message->type != MICROS_PM_MESSAGE_GETSID
        && message->type != MICROS_PM_MESSAGE_TCGETPGRP
        && message->type != MICROS_PM_MESSAGE_TCSETPGRP
        && message->type != MICROS_PM_MESSAGE_TIOCSCTTY
        && message->type != MICROS_PM_MESSAGE_GETCRED
        && message->type != MICROS_PM_MESSAGE_SETUID
        && message->type != MICROS_PM_MESSAGE_SETGID
        && message->type != MICROS_PM_MESSAGE_GROUPS
        && message->type != MICROS_PM_MESSAGE_CLOCK
        && message->type != MICROS_PM_MESSAGE_NANOSLEEP
        && message->type != MICROS_PM_MESSAGE_ITIMER
        && message->type != MICROS_PM_MESSAGE_TIMER
        && message->type != MICROS_PM_MESSAGE_GETRUSAGE
        && message->type != MICROS_PM_MESSAGE_RLIMIT
        && message->type != MICROS_PM_MESSAGE_PTRACE
        && message->type != MICROS_PM_MESSAGE_SHUTDOWN
        && message->type != MICROS_PM_MESSAGE_LOAD_INFO
        && message->type != MICROS_PM_MESSAGE_SIGQUEUE
        && message->type != MICROS_PM_MESSAGE_SIGTIMEDWAIT
        && message->type != MICROS_PM_MESSAGE_PRIORITY
        && message->type != MICROS_PM_MESSAGE_SERVICE
        && message->type != MICROS_PM_MESSAGE_SANDBOX
        && message->type != MICROS_PM_MESSAGE_CONTAINER
        && message->type != MICROS_PM_MESSAGE_AFFINITY
    ) {
        return MICROS_PM_PROTOCOL_BAD_TYPE;
    }

    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_PM_PROTOCOL_VERSION) {
        return MICROS_PM_PROTOCOL_BAD_VERSION;
    }
    flags = read_u32_le(&message->payload[4]);
    if (message->type == MICROS_PM_MESSAGE_EXIT) {
        if (
            flags != 0
            || !pm_common_bytes_are_zero(&message->payload[12], 36)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_FORK) {
        if (
            flags != 0
            || !pm_common_bytes_are_zero(&message->payload[8], 40)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_WAIT) {
        uint32_t rusage_grant = read_u32_le(&message->payload[24]);
        bool want_rusage = (flags & MICROS_PM_WAIT_RUSAGE) != 0;

        if (
            (flags & ~MICROS_PM_WAIT_DEFINED_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 8)
            || !pm_common_bytes_are_zero(&message->payload[28], 20)
            || (want_rusage && (rusage_grant == 0 || rusage_grant == MICROS_GRANT_NONE))
            || (!want_rusage && rusage_grant != 0)
            || (want_rusage && (flags & MICROS_PM_WAIT_NOWAIT) != 0)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_GETRUSAGE) {
        uint32_t grant = read_u32_le(&message->payload[8]);

        if (
            (flags != MICROS_PM_RUSAGE_SELF && flags != MICROS_PM_RUSAGE_CHILDREN)
            || grant == MICROS_GRANT_NONE
            || !pm_common_bytes_are_zero(&message->payload[12], 36)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_RLIMIT) {
        uint32_t resource = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t rlim_cur = pm_common_read_u64_le(&message->payload[16]);
        uint64_t rlim_max = pm_common_read_u64_le(&message->payload[24]);

        if (
            (flags != MICROS_PM_RLIMIT_GET && flags != MICROS_PM_RLIMIT_SET)
            || resource > MICROS_PM_RLIMIT_MAX
            || pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags == MICROS_PM_RLIMIT_GET && (rlim_cur != 0 || rlim_max != 0))
            || (flags == MICROS_PM_RLIMIT_SET && rlim_cur > rlim_max)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SANDBOX) {
        uint32_t subflags = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t v0 = pm_common_read_u64_le(&message->payload[16]);
        uint64_t v1 = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0U
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || flags > MICROS_PM_SANDBOX_OP_KILL_SELF
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
        if (flags == MICROS_PM_SANDBOX_OP_PLEDGE) {
            if (
                subflags == 0U
                || (subflags & ~MICROS_PM_SANDBOX_PLEDGE_OP_MASK) != 0U
                || v0 > UINT32_MAX || v1 > UINT32_MAX
                || (((uint32_t)v0) & ~MICROS_PLEDGE_DEFINED_MASK) != 0U
                || (((uint32_t)v1) & ~MICROS_PLEDGE_DEFINED_MASK) != 0U
                || ((subflags & MICROS_PM_SANDBOX_PLEDGE_SET_CUR) == 0U && v0 != 0U)
                || ((subflags & MICROS_PM_SANDBOX_PLEDGE_SET_EXEC) == 0U && v1 != 0U)
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS) {
            if ((subflags & ~MICROS_PM_SANDBOX_NNP_IF_NONROOT) != 0U || v0 != 0U || v1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (subflags != 0U || v0 != 0U || v1 != 0U) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_CONTAINER) {
        uint32_t arg0 = read_u32_le(&message->payload[8]);
        uint32_t arg1 = read_u32_le(&message->payload[12]);
        uint64_t val0 = pm_common_read_u64_le(&message->payload[16]);
        uint64_t val1 = pm_common_read_u64_le(&message->payload[24]);

        if (!pm_common_bytes_are_zero(&message->payload[32], 16)
            || flags < MICROS_PM_CONTAINER_UNSHARE
            || flags > MICROS_PM_CONTAINER_CGROUP_QUERY) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
        switch (flags) {
        case MICROS_PM_CONTAINER_UNSHARE:
            if (arg0 == 0U || (arg0 & ~MICROS_CLONE_DEFINED_MASK) != 0U
                || arg1 != 0U || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_SETNS: {
            uint64_t ns_cap = 0U;

            if (arg0 == MICROS_CLONE_NEWNS) {
                ns_cap = MICROS_MNT_NS_CAPACITY;
            } else if (arg0 == MICROS_CLONE_NEWUTS) {
                ns_cap = MICROS_UTS_NS_CAPACITY;
            } else if (arg0 == MICROS_CLONE_NEWPID) {
                ns_cap = MICROS_PID_NS_CAPACITY;
            } else if (arg0 == MICROS_CLONE_NEWNET) {
                ns_cap = MICROS_NET_NS_CAPACITY;
            } else {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            if (arg1 >= ns_cap || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        }
        case MICROS_PM_CONTAINER_GET_INFO:
            if (val0 != 0U || val1 != 0U
                || (arg0 == 0U && arg1 != 0U)
                || (arg0 != 0U && (arg0 == MICROS_GRANT_NONE || arg1 != MICROS_UTS_HOSTNAME_MAX))) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_SETHOSTNAME:
            if (arg0 == 0U || arg0 == MICROS_GRANT_NONE
                || arg1 == 0U || arg1 >= MICROS_UTS_HOSTNAME_MAX
                || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_CGROUP_CREATE:
        case MICROS_PM_CONTAINER_CGROUP_DELETE:
            if (arg0 == 0U || arg0 == MICROS_GRANT_NONE
                || arg1 == 0U || arg1 >= MICROS_CGROUP_NAME_MAX
                || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_CGROUP_SET_LIMIT:
            if (arg0 == 0U || arg0 == MICROS_GRANT_NONE
                || arg1 != sizeof(struct micros_cgroup_limit_wire)
                || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_CGROUP_ATTACH:
            if (arg0 == 0U || arg0 == MICROS_GRANT_NONE
                || arg1 == 0U || arg1 >= MICROS_CGROUP_NAME_MAX
                || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        case MICROS_PM_CONTAINER_CGROUP_QUERY:
            if (arg0 == 0U || arg0 == MICROS_GRANT_NONE
                || arg1 != sizeof(struct micros_cgroup_snapshot)
                || val0 != 0U || val1 != 0U) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
            break;
        default:
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_AFFINITY) {
        uint64_t cpu_mask = pm_common_read_u64_le(&message->payload[16]);

        if (
            (flags != MICROS_PM_AFFINITY_GET && flags != MICROS_PM_AFFINITY_SET)
            || (flags == MICROS_PM_AFFINITY_GET && cpu_mask != 0U)
            || (flags == MICROS_PM_AFFINITY_SET && cpu_mask == 0U)
            || !pm_common_bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_PRIORITY) {
        uint32_t which = read_u32_le(&message->payload[8]);
        uint32_t raw_nice = read_u32_le(&message->payload[12]);

        if (
            (flags != MICROS_PM_PRIO_GET && flags != MICROS_PM_PRIO_SET)
            || which > MICROS_PM_PRIO_USER
            || (flags == MICROS_PM_PRIO_GET && raw_nice != 0)
            || !pm_common_bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_PTRACE) {
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[8]);
        uint64_t addr = pm_common_read_u64_le(&message->payload[16]);
        uint64_t data = pm_common_read_u64_le(&message->payload[24]);
        uint32_t grant = read_u32_le(&message->payload[32]);

        if (
            flags > MICROS_PM_PTRACE_GETEVENTMSG
            || !pm_common_bytes_are_zero(&message->payload[36], 12)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
        if (flags == MICROS_PM_PTRACE_TRACEME) {
            if (target_pid != 0 || addr != 0 || data != 0 || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == MICROS_PM_PTRACE_ATTACH
            || flags == MICROS_PM_PTRACE_KILL
            || flags == MICROS_PM_PTRACE_GETEVENTMSG
        ) {
            if (target_pid == 0 || addr != 0 || data != 0 || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == MICROS_PM_PTRACE_CONT
            || flags == MICROS_PM_PTRACE_DETACH
            || flags == MICROS_PM_PTRACE_SYSCALL
        ) {
            if (target_pid == 0 || addr != 0 || data > MICROS_SIGNAL_MAX || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_PTRACE_SETOPTIONS) {
            if (target_pid == 0 || addr != 0 || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_PTRACE_PEEKDATA || flags == MICROS_PM_PTRACE_PEEKTEXT) {
            if (target_pid == 0 || addr == 0 || data != 0 || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_PTRACE_POKEDATA || flags == MICROS_PM_PTRACE_POKETEXT) {
            if (target_pid == 0 || addr == 0 || grant != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else {
            /* GETREGS / SETREGS */
            if (target_pid == 0 || addr != 0 || data != 0
                || grant == 0 || grant == MICROS_GRANT_NONE) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        }
    } else if (message->type == MICROS_PM_MESSAGE_KILL) {
        uint32_t scope = read_u32_le(&message->payload[16]);
        uint64_t target_id = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags > MICROS_SIGNAL_MAX
            || scope > MICROS_PM_KILL_TARGET_ALL
            || (scope == MICROS_PM_KILL_TARGET_ALL && target_id != 0)
            || !pm_common_bytes_are_zero(&message->payload[20], 28)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SETPGID) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[24], 24)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == MICROS_PM_MESSAGE_GETPGID
        || message->type == MICROS_PM_MESSAGE_GETSID
    ) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SETSID) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_TCGETPGRP || message->type == MICROS_PM_MESSAGE_TIOCSCTTY) {
        if (!pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_TCSETPGRP) {
        if (!pm_common_bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGACTION) {
        uint32_t sa_flags = read_u32_le(&message->payload[8]);
        uint32_t disp = read_u32_le(&message->payload[12]);
        uint64_t handler_pc = pm_common_read_u64_le(&message->payload[16]);
        uint64_t restorer_pc = pm_common_read_u64_le(&message->payload[24]);
        uint64_t sa_mask = pm_common_read_u64_le(&message->payload[32]);
        bool query_only = (sa_flags & MICROS_PM_SIGACTION_QUERY_ONLY) != 0;

        if (
            !micros_signal_is_valid(flags)
            || (sa_flags & ~(MICROS_SA_DEFINED_MASK | MICROS_PM_SIGACTION_QUERY_ONLY)) != 0
            || disp > MICROS_SIG_CATCH
            || (sa_mask & ~MICROS_SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[40], 8)
            || (query_only
                && (disp != 0 || handler_pc != 0 || restorer_pc != 0
                    || sa_mask != 0 || (sa_flags & MICROS_SA_DEFINED_MASK) != 0))
            || (!query_only && disp == MICROS_SIG_CATCH
                && (handler_pc == 0 || (handler_pc % 2U) != 0
                    || restorer_pc == 0 || (restorer_pc % 2U) != 0))
            || (!query_only && disp != MICROS_SIG_CATCH
                && (handler_pc != 0 || restorer_pc != 0 || sa_mask != 0))
            || (!query_only && micros_signal_is_uncatchable(flags))
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGPROCMASK) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags > MICROS_SIG_SETMASK
            || (mask & ~MICROS_SIGNAL_ALL_MASK) != 0
            || (flags == MICROS_SIG_QUERY && mask != 0)
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGSUSPEND) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags != 0
            || (mask & ~MICROS_SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGQUEUE) {
        int32_t si_code = (int32_t)read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[16]);

        if (
            (flags != 0 && !micros_signal_is_valid(flags))
            || !micros_si_code_is_valid(si_code)
            || pad != 0
            || target_pid == 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGTIMEDWAIT) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);

        if (
            (flags & ~MICROS_PM_SIGWAIT_HAS_TIMEOUT) != 0
            || (mask & ~MICROS_SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || ((flags & MICROS_PM_SIGWAIT_HAS_TIMEOUT) == 0 && (sec != 0 || nsec != 0))
            || ((flags & MICROS_PM_SIGWAIT_HAS_TIMEOUT) != 0
                && (nsec >= MICROS_CLOCK_NS_PER_SEC
                    || sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
                    || sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec))
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_GETCRED) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == MICROS_PM_MESSAGE_SETUID
        || message->type == MICROS_PM_MESSAGE_SETGID
    ) {
        if (
            flags < MICROS_PM_CRED_SET_UID
            || flags > MICROS_PM_CRED_SET_RESUID
            || (flags <= MICROS_PM_CRED_SET_EUID
                && !pm_common_bytes_are_zero(&message->payload[12], 36))
            || (flags == MICROS_PM_CRED_SET_REUID
                && !pm_common_bytes_are_zero(&message->payload[16], 32))
            || (flags == MICROS_PM_CRED_SET_RESUID
                && !pm_common_bytes_are_zero(&message->payload[20], 28))
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_GROUPS) {
        uint32_t count = read_u32_le(&message->payload[8]);

        if (flags == MICROS_PM_GROUPS_GET) {
            if (!pm_common_bytes_are_zero(&message->payload[8], 40)) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_GROUPS_SET) {
            if (
                count > MICROS_CRED_GROUPS_MAX
                || !pm_common_bytes_are_zero(&message->payload[44], 4)
                || !pm_common_bytes_are_zero(
                    &message->payload[12 + count * 4],
                    (MICROS_CRED_GROUPS_MAX - count) * 4
                )
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_CLOCK) {
        uint32_t clock_id = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);
        bool pid_clock_id =
            (clock_id & MICROS_CLOCK_TAG_MASK) == MICROS_CLOCK_PID_TAG
            && (clock_id & MICROS_CLOCK_ID_MASK) != 0U;
        bool valid_clock_id =
            clock_id <= MICROS_CLOCK_THREAD_CPUTIME_ID || pid_clock_id;

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags != MICROS_PM_CLOCK_GETTIME
                && flags != MICROS_PM_CLOCK_SETTIME
                && flags != MICROS_PM_CLOCK_GETRES
                && flags != MICROS_PM_CLOCK_GETCPUCLOCKID)
            || (flags == MICROS_PM_CLOCK_GETCPUCLOCKID
                && (clock_id > MICROS_CLOCK_ID_MASK || sec != 0 || nsec != 0))
            || (flags != MICROS_PM_CLOCK_GETCPUCLOCKID && !valid_clock_id)
            || (flags != MICROS_PM_CLOCK_SETTIME && (sec != 0 || nsec != 0))
            || (flags == MICROS_PM_CLOCK_SETTIME
                && (clock_id != MICROS_CLOCK_REALTIME
                    || nsec >= MICROS_CLOCK_NS_PER_SEC
                    || sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
                    || sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec))
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_NANOSLEEP) {
        uint32_t sleep_flags = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags != MICROS_CLOCK_REALTIME && flags != MICROS_CLOCK_MONOTONIC)
            || (sleep_flags & ~MICROS_TIMER_ABSTIME) != 0
            || nsec >= MICROS_CLOCK_NS_PER_SEC
            || sec > (uint64_t)INT64_MAX / MICROS_CLOCK_NS_PER_SEC
            || sec * MICROS_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_ITIMER) {
        uint32_t which = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t val_ns = pm_common_read_u64_le(&message->payload[16]);
        uint64_t int_ns = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || which > MICROS_ITIMER_PROF
            || (flags != MICROS_PM_ITIMER_GET
                && flags != MICROS_PM_ITIMER_SET
                && flags != MICROS_PM_ITIMER_ALARM)
            || (flags == MICROS_PM_ITIMER_ALARM && which != MICROS_ITIMER_REAL)
            || (flags == MICROS_PM_ITIMER_GET && (val_ns != 0 || int_ns != 0))
            || (flags == MICROS_PM_ITIMER_ALARM && int_ns != 0)
            || val_ns > (uint64_t)INT64_MAX
            || int_ns > (uint64_t)INT64_MAX
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_TIMER) {
        uint32_t arg0 = read_u32_le(&message->payload[8]);
        uint32_t arg1 = read_u32_le(&message->payload[12]);
        uint64_t val_ns = pm_common_read_u64_le(&message->payload[16]);
        uint64_t int_ns = pm_common_read_u64_le(&message->payload[24]);

        if (!pm_common_bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
        if (flags == MICROS_PM_TIMER_CREATE) {
            if (
                (arg0 != MICROS_CLOCK_REALTIME && arg0 != MICROS_CLOCK_MONOTONIC)
                || (arg1 != 0 && arg1 != MICROS_TIMER_SIGEV_NONE
                    && !micros_signal_is_valid(arg1))
                || val_ns != 0
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == MICROS_PM_TIMER_SETTIME) {
            if (
                arg0 == 0
                || arg0 > UINT16_MAX
                || (arg1 & ~MICROS_TIMER_ABSTIME) != 0
                || val_ns > (uint64_t)INT64_MAX
                || int_ns > (uint64_t)INT64_MAX
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == MICROS_PM_TIMER_GETTIME
            || flags == MICROS_PM_TIMER_GETOVERRUN
            || flags == MICROS_PM_TIMER_DELETE
        ) {
            if (arg0 == 0 || arg0 > UINT16_MAX || arg1 != 0 || val_ns != 0 || int_ns != 0) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SIGRETURN) {
        uint64_t frame_sp = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags != 0
            || frame_sp == 0
            || (frame_sp % 16U) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SHUTDOWN) {
        uint32_t sd_flags = read_u32_le(&message->payload[8]);
        uint32_t grace_ms = read_u32_le(&message->payload[12]);

        if (
            (flags != MICROS_PM_SHUTDOWN_POWEROFF
                && flags != MICROS_PM_SHUTDOWN_REBOOT
                && flags != MICROS_PM_SHUTDOWN_HALT)
            || (sd_flags & ~MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE) != 0
            || grace_ms > MICROS_PM_SHUTDOWN_GRACE_MAX_MS
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_SERVICE) {
        uint32_t grant = read_u32_le(&message->payload[8]);
        uint32_t req_size = read_u32_le(&message->payload[12]);
        uint32_t max_restarts = read_u32_le(&message->payload[16]);
        uint32_t state_policy = read_u32_le(&message->payload[20]);

        if (
            grant == 0
            || grant == MICROS_GRANT_NONE
            || !pm_common_bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
        if (flags == MICROS_PM_SERVICE_OP_UP) {
            if (
                req_size < MICROS_PM_SERVICE_UP_HEADER_SIZE + 4U
                || req_size > MICROS_PM_SERVICE_UP_HEADER_SIZE
                    + MICROS_PM_SERVICE_CMDLINE_MAX
                    + MICROS_PM_SERVICE_HW_POLICY_SIZE
                || max_restarts > 16U
                || state_policy > 1U
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == MICROS_PM_SERVICE_OP_DOWN
            || flags == MICROS_PM_SERVICE_OP_RESTART
            || flags == MICROS_PM_SERVICE_OP_QUERY
        ) {
            if (
                req_size == 0
                || req_size > 31U
                || max_restarts != 0
                || state_policy != 0
            ) {
                return MICROS_PM_PROTOCOL_MALFORMED;
            }
        } else {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == MICROS_PM_MESSAGE_SPAWN
        || message->type == MICROS_PM_MESSAGE_EXEC
    ) {
        uint32_t request_size = read_u32_le(&message->payload[12]);
        bool is_fexec = (message->type == MICROS_PM_MESSAGE_EXEC)
            && (flags == MICROS_PM_EXEC_FLAG_FD);

        if (
            (!is_fexec && flags != 0)
            || request_size < MICROS_SPAWN_REQUEST_SIZE_MIN
            || request_size > MICROS_SPAWN_REQUEST_SIZE_MAX
            || (!is_fexec && !pm_common_bytes_are_zero(&message->payload[16], 32))
            || (is_fexec && !pm_common_bytes_are_zero(&message->payload[20], 28))
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == MICROS_PM_MESSAGE_LOAD_INFO) {
        uint32_t grant = read_u32_le(&message->payload[8]);
        uint32_t req_size = read_u32_le(&message->payload[12]);

        if (
            (flags & ~MICROS_PM_LOAD_INFO_FLAG_SYSCONF) != 0U
            || grant == 0
            || grant == MICROS_GRANT_NONE
            || req_size != MICROS_LOAD_INFO_SIZE
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return MICROS_PM_PROTOCOL_MALFORMED;
        }
    } else if (
        (flags & ~MICROS_PM_PROCESS_LIST_FLAG_SYSTEM) != 0
        || read_u32_le(&message->payload[12])
            != MICROS_PM_PROCESS_LIST_BUFFER_SIZE
        || pm_common_read_u64_le(&message->payload[16]) != 0
        || !pm_common_bytes_are_zero(&message->payload[24], 24)
    ) {
        return MICROS_PM_PROTOCOL_MALFORMED;
    }
    if (message->reply_token == 0) {
        return MICROS_PM_PROTOCOL_INVARIANT;
    }

    pm_common_zero_bytes(&decoded, sizeof(decoded));
    decoded.type = message->type;
    decoded.flags = flags;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    if (message->type == MICROS_PM_MESSAGE_EXIT) {
        decoded.exit_code = (int32_t)read_u32_le(
            &message->payload[8]
        );
    } else if (message->type == MICROS_PM_MESSAGE_WAIT) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.grant = read_u32_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_GETRUSAGE) {
        decoded.grant = read_u32_le(&message->payload[8]);
    } else if (message->type == MICROS_PM_MESSAGE_RLIMIT
               || message->type == MICROS_PM_MESSAGE_SANDBOX) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_CONTAINER) {
        decoded.cred_a = read_u32_le(&message->payload[8]);
        decoded.cred_b = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_AFFINITY) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
    } else if (message->type == MICROS_PM_MESSAGE_PRIORITY) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_arg1 = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
    } else if (message->type == MICROS_PM_MESSAGE_PTRACE) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
        decoded.grant = read_u32_le(&message->payload[32]);
    } else if (message->type == MICROS_PM_MESSAGE_SHUTDOWN) {
        decoded.time_arg0 = flags;
        decoded.flags = read_u32_le(&message->payload[8]);
        decoded.signal_number = read_u32_le(&message->payload[12]);
    } else if (message->type == MICROS_PM_MESSAGE_SERVICE) {
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.request_size = read_u32_le(&message->payload[12]);
        decoded.time_arg0 = read_u32_le(&message->payload[16]);
        decoded.time_arg1 = read_u32_le(&message->payload[20]);
    } else if (message->type == MICROS_PM_MESSAGE_KILL) {
        decoded.flags = 0;
        decoded.signal_number = flags;
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.target_scope = read_u32_le(&message->payload[16]);
    } else if (message->type == MICROS_PM_MESSAGE_SETPGID) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.secondary_id = pm_common_read_u64_le(&message->payload[16]);
    } else if (
        message->type == MICROS_PM_MESSAGE_GETPGID
        || message->type == MICROS_PM_MESSAGE_GETSID
        || message->type == MICROS_PM_MESSAGE_TCSETPGRP
    ) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
    } else if (
        message->type == MICROS_PM_MESSAGE_SETSID
        || message->type == MICROS_PM_MESSAGE_TCGETPGRP
        || message->type == MICROS_PM_MESSAGE_TIOCSCTTY
        || message->type == MICROS_PM_MESSAGE_GETCRED
    ) {
        /* flags carries fd for TCGETPGRP and 0 for SETSID/GETCRED. */
    } else if (
        message->type == MICROS_PM_MESSAGE_SETUID
        || message->type == MICROS_PM_MESSAGE_SETGID
    ) {
        decoded.cred_a = read_u32_le(&message->payload[8]);
        decoded.cred_b = read_u32_le(&message->payload[12]);
        decoded.cred_c = read_u32_le(&message->payload[16]);
    } else if (message->type == MICROS_PM_MESSAGE_GROUPS) {
        decoded.cred_count = read_u32_le(&message->payload[8]);
        for (size_t i = 0; i < decoded.cred_count; ++i) {
            decoded.cred_groups[i] = read_u32_le(&message->payload[12 + i * 4]);
        }
    } else if (
        message->type == MICROS_PM_MESSAGE_CLOCK
        || message->type == MICROS_PM_MESSAGE_NANOSLEEP
        || message->type == MICROS_PM_MESSAGE_ITIMER
        || message->type == MICROS_PM_MESSAGE_TIMER
    ) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_arg1 = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_SIGACTION) {
        decoded.signal_number = flags;
        decoded.flags = read_u32_le(&message->payload[8]);
        decoded.signal_disposition = read_u32_le(&message->payload[12]);
        decoded.signal_handler_pc = pm_common_read_u64_le(&message->payload[16]);
        decoded.signal_restorer_pc = pm_common_read_u64_le(&message->payload[24]);
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[32]);
    } else if (
        message->type == MICROS_PM_MESSAGE_SIGPROCMASK
        || message->type == MICROS_PM_MESSAGE_SIGSUSPEND
    ) {
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[8]);
    } else if (message->type == MICROS_PM_MESSAGE_SIGQUEUE) {
        decoded.signal_number = flags;
        decoded.exit_code = (int32_t)read_u32_le(&message->payload[8]);
        decoded.child_pid = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_SIGTIMEDWAIT) {
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == MICROS_PM_MESSAGE_SIGRETURN) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
    } else if (message->type != MICROS_PM_MESSAGE_FORK) {
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.request_size = read_u32_le(&message->payload[12]);
        if (message->type == MICROS_PM_MESSAGE_EXEC && flags == MICROS_PM_EXEC_FLAG_FD) {
            decoded.time_arg0 = read_u32_le(&message->payload[16]);
        }
    }
    pm_common_copy_bytes(request, &decoded, sizeof(*request));
    return MICROS_PM_PROTOCOL_OK;
}

enum micros_pm_model_error micros_pm_build_result(
    uint32_t request_type,
    enum micros_pm_result result,
    uint64_t child_pid,
    enum micros_pm_exit_kind exit_kind,
    int32_t exit_code,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || (request_type & MICROS_IPC_TYPE_KERNEL_MASK) != 0
        || request_type == MICROS_PM_MESSAGE_PROCESS_LIST
        || !result_is_defined(result)
        || !exit_kind_is_defined(exit_kind)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    if (result == MICROS_PM_RESULT_OK) {
        if (request_type == MICROS_PM_MESSAGE_WAIT) {
            if (
                (
                    child_pid == 0
                    && (
                        exit_kind != MICROS_PM_EXIT_NONE
                        || exit_code != 0
                    )
                )
                || (
                    child_pid != 0
                    && exit_kind != MICROS_PM_EXIT_NORMAL
                    && exit_kind != MICROS_PM_EXIT_FAULT
                    && exit_kind != MICROS_PM_EXIT_SIGNALED
                    && exit_kind != MICROS_PM_EXIT_STOPPED
                    && exit_kind != MICROS_PM_EXIT_CONTINUED
                )
            ) {
                return MICROS_PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            request_type == MICROS_PM_MESSAGE_KILL
            || request_type == MICROS_PM_MESSAGE_SIGQUEUE
            || request_type == MICROS_PM_MESSAGE_SETPGID
            || request_type == MICROS_PM_MESSAGE_TCSETPGRP
            || request_type == MICROS_PM_MESSAGE_TIOCSCTTY
            || request_type == MICROS_PM_MESSAGE_SETUID
            || request_type == MICROS_PM_MESSAGE_SETGID
            || request_type == MICROS_PM_MESSAGE_GROUPS
            || request_type == MICROS_PM_MESSAGE_SHUTDOWN
            || request_type == MICROS_PM_MESSAGE_LOAD_INFO
            || request_type == MICROS_PM_MESSAGE_CLOCK
            || request_type == MICROS_PM_MESSAGE_NANOSLEEP
            || request_type == MICROS_PM_MESSAGE_ITIMER
            || request_type == MICROS_PM_MESSAGE_TIMER
        ) {
            if (child_pid != 0 || exit_kind != MICROS_PM_EXIT_NONE || exit_code != 0) {
                return MICROS_PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            request_type == MICROS_PM_MESSAGE_GETPGID
            || request_type == MICROS_PM_MESSAGE_GETSID
        ) {
            if (exit_kind != MICROS_PM_EXIT_NONE || exit_code != 0) {
                return MICROS_PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            (request_type != MICROS_PM_MESSAGE_SPAWN
                && request_type != MICROS_PM_MESSAGE_FORK
                && request_type != MICROS_PM_MESSAGE_SETSID
                && request_type != MICROS_PM_MESSAGE_TCGETPGRP)
            || child_pid == 0
            || exit_kind != MICROS_PM_EXIT_NONE
            || exit_code != 0
        ) {
            return MICROS_PM_MODEL_ERROR_ARGUMENT;
        }
    } else if (
        child_pid != 0
        || exit_kind != MICROS_PM_EXIT_NONE
        || exit_code != 0
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }

    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], request_type);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    pm_common_write_u64_le(&built.payload[16], child_pid);
    write_u32_le(&built.payload[24], (uint32_t)exit_kind);
    write_u32_le(&built.payload[28], (uint32_t)exit_code);
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_process_list_result(
    enum micros_pm_result result,
    uint32_t record_count,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (
            result == MICROS_PM_RESULT_OK
            && record_count > MICROS_PM_PROCESS_RECORD_CAPACITY
        )
        || (
            result != MICROS_PM_RESULT_OK
            && record_count != 0
        )
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(
        &built.payload[4],
        MICROS_PM_MESSAGE_PROCESS_LIST
    );
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], record_count);
        write_u32_le(
            &built.payload[24],
            MICROS_PM_PROCESS_RECORD_SIZE
        );
        write_u32_le(
            &built.payload[28],
            MICROS_PM_PROCESS_RECORD_CAPACITY
        );
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_service_result(
    enum micros_pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    micros_endpoint_t endpoint,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (message == NULL || !result_is_defined(result)) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_SERVICE);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], pid);
        built.payload[24] = rs_state;
        built.payload[25] = restart_count;
        built.payload[26] = max_restarts;
        built.payload[27] = state_policy;
        write_u32_le(&built.payload[28], instance_id);
        write_u32_le(&built.payload[32], endpoint);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_sigaction_result(
    enum micros_pm_result result,
    uint32_t old_flags,
    uint32_t old_disposition,
    uint64_t old_handler_pc,
    uint64_t old_restorer_pc,
    uint64_t old_mask,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != MICROS_PM_RESULT_OK
            && (old_flags != 0 || old_disposition != 0 || old_handler_pc != 0
                || old_restorer_pc != 0 || old_mask != 0))
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_SIGACTION);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        write_u32_le(
            &built.payload[12],
            (old_flags & MICROS_SA_DEFINED_MASK) | ((old_disposition & UINT32_C(0xffff)) << 16)
        );
        pm_common_write_u64_le(&built.payload[16], old_handler_pc);
        pm_common_write_u64_le(&built.payload[24], old_restorer_pc);
        pm_common_write_u64_le(&built.payload[32], old_mask);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_sigprocmask_result(
    enum micros_pm_result result,
    uint64_t old_mask,
    uint64_t pending_mask,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != MICROS_PM_RESULT_OK && (old_mask != 0 || pending_mask != 0))
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_SIGPROCMASK);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], old_mask);
        pm_common_write_u64_le(&built.payload[24], pending_mask);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_sigwait_result(
    enum micros_pm_result result,
    uint32_t signo,
    int32_t si_code,
    uint32_t si_pid,
    uint32_t si_uid,
    uint64_t si_value,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != MICROS_PM_RESULT_OK
            && (signo != 0 || si_code != 0 || si_pid != 0 || si_uid != 0 || si_value != 0))
        || (result == MICROS_PM_RESULT_OK
            && (!micros_signal_is_valid(signo) || !micros_si_code_is_valid(si_code)))
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_SIGTIMEDWAIT);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        write_u32_le(&built.payload[12], signo);
        write_u32_le(&built.payload[16], (uint32_t)si_code);
        write_u32_le(&built.payload[20], si_pid);
        write_u32_le(&built.payload[24], si_uid);
        pm_common_write_u64_le(&built.payload[32], si_value);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_cred_result(
    enum micros_pm_result result,
    uint32_t ngroups,
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result == MICROS_PM_RESULT_OK && ngroups > MICROS_CRED_GROUPS_MAX)
        || (result != MICROS_PM_RESULT_OK
            && (ngroups != 0 || ruid != 0 || euid != 0 || suid != 0
                || rgid != 0 || egid != 0 || sgid != 0))
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_GETCRED);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        write_u32_le(&built.payload[12], ngroups);
        write_u32_le(&built.payload[16], ruid);
        write_u32_le(&built.payload[20], euid);
        write_u32_le(&built.payload[24], suid);
        write_u32_le(&built.payload[28], rgid);
        write_u32_le(&built.payload[32], egid);
        write_u32_le(&built.payload[36], sgid);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_build_groups_result(
    enum micros_pm_result result,
    uint32_t ngroups,
    const uint32_t groups[MICROS_CRED_GROUPS_MAX],
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result == MICROS_PM_RESULT_OK
            && (ngroups > MICROS_CRED_GROUPS_MAX || (ngroups > 0 && groups == NULL)))
        || (result != MICROS_PM_RESULT_OK && ngroups != 0)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = MICROS_PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], MICROS_PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], MICROS_PM_MESSAGE_GROUPS);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_PM_RESULT_OK) {
        write_u32_le(&built.payload[12], ngroups);
        for (size_t i = 0; i < ngroups; ++i) {
            write_u32_le(&built.payload[16 + i * 4], groups[i]);
        }
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return MICROS_PM_MODEL_OK;
}
