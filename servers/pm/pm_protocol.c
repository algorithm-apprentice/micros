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

static bool result_is_defined(enum pm_result result)
{
    return (
        result >= PM_RESULT_SANDBOX
        && result <= PM_RESULT_OK
    );
}

static bool exit_kind_is_defined(enum pm_exit_kind kind)
{
    return (
        kind == PM_EXIT_NONE
        || kind == PM_EXIT_NORMAL
        || kind == PM_EXIT_FAULT
        || kind == PM_EXIT_SIGNALED
        || kind == PM_EXIT_STOPPED
        || kind == PM_EXIT_CONTINUED
    );
}

enum pm_protocol_status pm_decode_request(
    const struct ipc_message *message,
    struct pm_request *request
)
{
    struct pm_request decoded;
    uint32_t version;
    uint32_t flags;

    if (message == NULL || request == NULL) {
        return PM_PROTOCOL_INVARIANT;
    }
    if (
        message->type != PM_MESSAGE_EXIT
        && message->type != PM_MESSAGE_WAIT
        && message->type != PM_MESSAGE_SPAWN
        && message->type != PM_MESSAGE_PROCESS_LIST
        && message->type != PM_MESSAGE_EXEC
        && message->type != PM_MESSAGE_FORK
        && message->type != PM_MESSAGE_KILL
        && message->type != PM_MESSAGE_SIGACTION
        && message->type != PM_MESSAGE_SIGPROCMASK
        && message->type != PM_MESSAGE_SIGSUSPEND
        && message->type != PM_MESSAGE_SIGRETURN
        && message->type != PM_MESSAGE_SETPGID
        && message->type != PM_MESSAGE_GETPGID
        && message->type != PM_MESSAGE_SETSID
        && message->type != PM_MESSAGE_GETSID
        && message->type != PM_MESSAGE_TCGETPGRP
        && message->type != PM_MESSAGE_TCSETPGRP
        && message->type != PM_MESSAGE_TIOCSCTTY
        && message->type != PM_MESSAGE_GETCRED
        && message->type != PM_MESSAGE_SETUID
        && message->type != PM_MESSAGE_SETGID
        && message->type != PM_MESSAGE_GROUPS
        && message->type != PM_MESSAGE_CLOCK
        && message->type != PM_MESSAGE_NANOSLEEP
        && message->type != PM_MESSAGE_ITIMER
        && message->type != PM_MESSAGE_TIMER
        && message->type != PM_MESSAGE_GETRUSAGE
        && message->type != PM_MESSAGE_RLIMIT
        && message->type != PM_MESSAGE_PTRACE
        && message->type != PM_MESSAGE_SHUTDOWN
        && message->type != PM_MESSAGE_LOAD_INFO
        && message->type != PM_MESSAGE_SIGQUEUE
        && message->type != PM_MESSAGE_SIGTIMEDWAIT
        && message->type != PM_MESSAGE_PRIORITY
        && message->type != PM_MESSAGE_SERVICE
        && message->type != PM_MESSAGE_SANDBOX
        && message->type != PM_MESSAGE_CONTAINER
        && message->type != PM_MESSAGE_AFFINITY
    ) {
        return PM_PROTOCOL_BAD_TYPE;
    }

    version = read_u32_le(&message->payload[0]);
    if (version != PM_PROTOCOL_VERSION) {
        return PM_PROTOCOL_BAD_VERSION;
    }
    flags = read_u32_le(&message->payload[4]);
    if (message->type == PM_MESSAGE_EXIT) {
        if (
            flags != 0
            || !pm_common_bytes_are_zero(&message->payload[12], 36)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_FORK) {
        if (
            flags != 0
            || !pm_common_bytes_are_zero(&message->payload[8], 40)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_WAIT) {
        uint32_t rusage_grant = read_u32_le(&message->payload[24]);
        bool want_rusage = (flags & PM_WAIT_RUSAGE) != 0;

        if (
            (flags & ~PM_WAIT_DEFINED_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 8)
            || !pm_common_bytes_are_zero(&message->payload[28], 20)
            || (want_rusage && (rusage_grant == 0 || rusage_grant == GRANT_NONE))
            || (!want_rusage && rusage_grant != 0)
            || (want_rusage && (flags & PM_WAIT_NOWAIT) != 0)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_GETRUSAGE) {
        uint32_t grant = read_u32_le(&message->payload[8]);

        if (
            (flags != PM_RUSAGE_SELF && flags != PM_RUSAGE_CHILDREN)
            || grant == GRANT_NONE
            || !pm_common_bytes_are_zero(&message->payload[12], 36)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_RLIMIT) {
        uint32_t resource = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t rlim_cur = pm_common_read_u64_le(&message->payload[16]);
        uint64_t rlim_max = pm_common_read_u64_le(&message->payload[24]);

        if (
            (flags != PM_RLIMIT_GET && flags != PM_RLIMIT_SET)
            || resource > PM_RLIMIT_MAX
            || pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags == PM_RLIMIT_GET && (rlim_cur != 0 || rlim_max != 0))
            || (flags == PM_RLIMIT_SET && rlim_cur > rlim_max)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SANDBOX) {
        uint32_t subflags = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t v0 = pm_common_read_u64_le(&message->payload[16]);
        uint64_t v1 = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0U
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || flags > PM_SANDBOX_OP_SEAL_LDSO
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
        if (flags == PM_SANDBOX_OP_PLEDGE) {
            if (
                subflags == 0U
                || (subflags & ~PM_SANDBOX_PLEDGE_OP_MASK) != 0U
                || v0 > UINT32_MAX || v1 > UINT32_MAX
                || (((uint32_t)v0) & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
                || (((uint32_t)v1) & ~SANDBOX_PLEDGE_DEFINED_MASK) != 0U
                || ((subflags & PM_SANDBOX_PLEDGE_SET_CUR) == 0U && v0 != 0U)
                || ((subflags & PM_SANDBOX_PLEDGE_SET_EXEC) == 0U && v1 != 0U)
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SANDBOX_OP_SET_NO_NEW_PRIVS) {
            if ((subflags & ~PM_SANDBOX_NNP_IF_NONROOT) != 0U || v0 != 0U || v1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (subflags != 0U || v0 != 0U || v1 != 0U) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_CONTAINER) {
        uint32_t arg0 = read_u32_le(&message->payload[8]);
        uint32_t arg1 = read_u32_le(&message->payload[12]);
        uint64_t val0 = pm_common_read_u64_le(&message->payload[16]);
        uint64_t val1 = pm_common_read_u64_le(&message->payload[24]);

        if (!pm_common_bytes_are_zero(&message->payload[32], 16)
            || flags < PM_CONTAINER_UNSHARE
            || flags > PM_CONTAINER_CGROUP_QUERY) {
            return PM_PROTOCOL_MALFORMED;
        }
        switch (flags) {
        case PM_CONTAINER_UNSHARE:
            if (arg0 == 0U || (arg0 & ~KCLONE_DEFINED_MASK) != 0U
                || arg1 != 0U || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_SETNS: {
            uint64_t ns_cap = 0U;

            if (arg0 == KCLONE_NEWNS) {
                ns_cap = MNT_NS_CAPACITY;
            } else if (arg0 == KCLONE_NEWUTS) {
                ns_cap = UTS_NS_CAPACITY;
            } else if (arg0 == KCLONE_NEWPID) {
                ns_cap = PID_NS_CAPACITY;
            } else if (arg0 == KCLONE_NEWNET) {
                ns_cap = NET_NS_CAPACITY;
            } else {
                return PM_PROTOCOL_MALFORMED;
            }
            if (arg1 >= ns_cap || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        }
        case PM_CONTAINER_GET_INFO:
            if (val0 != 0U || val1 != 0U
                || (arg0 == 0U && arg1 != 0U)
                || (arg0 != 0U && (arg0 == GRANT_NONE || arg1 != UTS_HOSTNAME_MAX))) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_SETHOSTNAME:
            if (arg0 == 0U || arg0 == GRANT_NONE
                || arg1 == 0U || arg1 >= UTS_HOSTNAME_MAX
                || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_CGROUP_CREATE:
        case PM_CONTAINER_CGROUP_DELETE:
            if (arg0 == 0U || arg0 == GRANT_NONE
                || arg1 == 0U || arg1 >= PM_CGROUP_NAME_MAX
                || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_CGROUP_SET_LIMIT:
            if (arg0 == 0U || arg0 == GRANT_NONE
                || arg1 != sizeof(struct cgroup_limit_wire)
                || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_CGROUP_ATTACH:
            if (arg0 == 0U || arg0 == GRANT_NONE
                || arg1 == 0U || arg1 >= PM_CGROUP_NAME_MAX
                || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        case PM_CONTAINER_CGROUP_QUERY:
            if (arg0 == 0U || arg0 == GRANT_NONE
                || arg1 != sizeof(struct cgroup_snapshot)
                || val0 != 0U || val1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
            break;
        default:
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_AFFINITY) {
        uint64_t cpu_mask = pm_common_read_u64_le(&message->payload[16]);

        if (
            (flags != PM_AFFINITY_GET && flags != PM_AFFINITY_SET)
            || (flags == PM_AFFINITY_GET && cpu_mask != 0U)
            || (flags == PM_AFFINITY_SET && cpu_mask == 0U)
            || !pm_common_bytes_are_zero(&message->payload[24], 24)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_PRIORITY) {
        uint32_t which = read_u32_le(&message->payload[8]);
        uint32_t raw_nice = read_u32_le(&message->payload[12]);

        if (
            (flags != PM_PRIO_GET && flags != PM_PRIO_SET)
            || which > PM_PRIO_USER
            || (flags == PM_PRIO_GET && raw_nice != 0)
            || !pm_common_bytes_are_zero(&message->payload[24], 24)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_PTRACE) {
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[8]);
        uint64_t addr = pm_common_read_u64_le(&message->payload[16]);
        uint64_t data = pm_common_read_u64_le(&message->payload[24]);
        uint32_t grant = read_u32_le(&message->payload[32]);

        if (
            flags > PM_PTRACE_GETEVENTMSG
            || !pm_common_bytes_are_zero(&message->payload[36], 12)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
        if (flags == PM_PTRACE_TRACEME) {
            if (target_pid != 0 || addr != 0 || data != 0 || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == PM_PTRACE_ATTACH
            || flags == PM_PTRACE_KILL
            || flags == PM_PTRACE_GETEVENTMSG
        ) {
            if (target_pid == 0 || addr != 0 || data != 0 || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == PM_PTRACE_CONT
            || flags == PM_PTRACE_DETACH
            || flags == PM_PTRACE_SYSCALL
        ) {
            if (target_pid == 0 || addr != 0 || data > SIGNAL_MAX || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_PTRACE_SETOPTIONS) {
            if (target_pid == 0 || addr != 0 || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_PTRACE_PEEKDATA || flags == PM_PTRACE_PEEKTEXT) {
            if (target_pid == 0 || addr == 0 || data != 0 || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_PTRACE_POKEDATA || flags == PM_PTRACE_POKETEXT) {
            if (target_pid == 0 || addr == 0 || grant != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else {
            /* GETREGS / SETREGS */
            if (target_pid == 0 || addr != 0 || data != 0
                || grant == 0 || grant == GRANT_NONE) {
                return PM_PROTOCOL_MALFORMED;
            }
        }
    } else if (message->type == PM_MESSAGE_KILL) {
        uint32_t scope = read_u32_le(&message->payload[16]);
        uint64_t target_id = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags > SIGNAL_MAX
            || scope > PM_KILL_TARGET_ALL
            || (scope == PM_KILL_TARGET_ALL && target_id != 0)
            || !pm_common_bytes_are_zero(&message->payload[20], 28)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SETPGID) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[24], 24)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == PM_MESSAGE_GETPGID
        || message->type == PM_MESSAGE_GETSID
    ) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[16], 32)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SETSID) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_TCGETPGRP || message->type == PM_MESSAGE_TIOCSCTTY) {
        if (!pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_TCSETPGRP) {
        if (!pm_common_bytes_are_zero(&message->payload[16], 32)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGACTION) {
        uint32_t sa_flags = read_u32_le(&message->payload[8]);
        uint32_t disp = read_u32_le(&message->payload[12]);
        uint64_t handler_pc = pm_common_read_u64_le(&message->payload[16]);
        uint64_t restorer_pc = pm_common_read_u64_le(&message->payload[24]);
        uint64_t sa_mask = pm_common_read_u64_le(&message->payload[32]);
        bool query_only = (sa_flags & PM_SIGACTION_QUERY_ONLY) != 0;

        if (
            !signal_is_valid(flags)
            || (sa_flags & ~(KSA_DEFINED_MASK | PM_SIGACTION_QUERY_ONLY)) != 0
            || disp > KSIG_CATCH
            || (sa_mask & ~SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[40], 8)
            || (query_only
                && (disp != 0 || handler_pc != 0 || restorer_pc != 0
                    || sa_mask != 0 || (sa_flags & KSA_DEFINED_MASK) != 0))
            || (!query_only && disp == KSIG_CATCH
                && (handler_pc == 0 || (handler_pc % 2U) != 0
                    || restorer_pc == 0 || (restorer_pc % 2U) != 0))
            || (!query_only && disp != KSIG_CATCH
                && (handler_pc != 0 || restorer_pc != 0 || sa_mask != 0))
            || (!query_only && signal_is_uncatchable(flags))
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGPROCMASK) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags > KSIG_SETMASK
            || (mask & ~SIGNAL_ALL_MASK) != 0
            || (flags == KSIG_QUERY && mask != 0)
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGSUSPEND) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags != 0
            || (mask & ~SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGQUEUE) {
        int32_t si_code = (int32_t)read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t target_pid = pm_common_read_u64_le(&message->payload[16]);

        if (
            (flags != 0 && !signal_is_valid(flags))
            || !ksig_si_code_is_valid(si_code)
            || pad != 0
            || target_pid == 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGTIMEDWAIT) {
        uint64_t mask = pm_common_read_u64_le(&message->payload[8]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);

        if (
            (flags & ~PM_SIGWAIT_HAS_TIMEOUT) != 0
            || (mask & ~SIGNAL_ALL_MASK) != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || ((flags & PM_SIGWAIT_HAS_TIMEOUT) == 0 && (sec != 0 || nsec != 0))
            || ((flags & PM_SIGWAIT_HAS_TIMEOUT) != 0
                && (nsec >= PM_CLOCK_NS_PER_SEC
                    || sec > (uint64_t)INT64_MAX / PM_CLOCK_NS_PER_SEC
                    || sec * PM_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec))
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_GETCRED) {
        if (flags != 0 || !pm_common_bytes_are_zero(&message->payload[8], 40)) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == PM_MESSAGE_SETUID
        || message->type == PM_MESSAGE_SETGID
    ) {
        if (
            flags < PM_CRED_SET_UID
            || flags > PM_CRED_SET_RESUID
            || (flags <= PM_CRED_SET_EUID
                && !pm_common_bytes_are_zero(&message->payload[12], 36))
            || (flags == PM_CRED_SET_REUID
                && !pm_common_bytes_are_zero(&message->payload[16], 32))
            || (flags == PM_CRED_SET_RESUID
                && !pm_common_bytes_are_zero(&message->payload[20], 28))
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_GROUPS) {
        uint32_t count = read_u32_le(&message->payload[8]);

        if (flags == PM_GROUPS_GET) {
            if (!pm_common_bytes_are_zero(&message->payload[8], 40)) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_GROUPS_SET) {
            if (
                count > PM_CRED_GROUPS_MAX
                || !pm_common_bytes_are_zero(&message->payload[44], 4)
                || !pm_common_bytes_are_zero(
                    &message->payload[12 + count * 4],
                    (PM_CRED_GROUPS_MAX - count) * 4
                )
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_CLOCK) {
        uint32_t clock_id = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);
        bool pid_clock_id =
            (clock_id & PM_CLOCK_TAG_MASK) == PM_CLOCK_PID_TAG
            && (clock_id & PM_CLOCK_ID_MASK) != 0U;
        bool valid_clock_id =
            clock_id <= PM_CLOCK_THREAD_CPUTIME_ID || pid_clock_id;

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags != PM_CLOCK_GETTIME
                && flags != PM_CLOCK_SETTIME
                && flags != PM_CLOCK_GETRES
                && flags != PM_CLOCK_GETCPUCLOCKID)
            || (flags == PM_CLOCK_GETCPUCLOCKID
                && (clock_id > PM_CLOCK_ID_MASK || sec != 0 || nsec != 0))
            || (flags != PM_CLOCK_GETCPUCLOCKID && !valid_clock_id)
            || (flags != PM_CLOCK_SETTIME && (sec != 0 || nsec != 0))
            || (flags == PM_CLOCK_SETTIME
                && (clock_id != PM_CLOCK_REALTIME
                    || nsec >= PM_CLOCK_NS_PER_SEC
                    || sec > (uint64_t)INT64_MAX / PM_CLOCK_NS_PER_SEC
                    || sec * PM_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec))
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_NANOSLEEP) {
        uint32_t sleep_flags = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t sec = pm_common_read_u64_le(&message->payload[16]);
        uint64_t nsec = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || (flags != PM_CLOCK_REALTIME && flags != PM_CLOCK_MONOTONIC)
            || (sleep_flags & ~PM_TIMER_ABSTIME) != 0
            || nsec >= PM_CLOCK_NS_PER_SEC
            || sec > (uint64_t)INT64_MAX / PM_CLOCK_NS_PER_SEC
            || sec * PM_CLOCK_NS_PER_SEC > (uint64_t)INT64_MAX - nsec
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_ITIMER) {
        uint32_t which = read_u32_le(&message->payload[8]);
        uint32_t pad = read_u32_le(&message->payload[12]);
        uint64_t val_ns = pm_common_read_u64_le(&message->payload[16]);
        uint64_t int_ns = pm_common_read_u64_le(&message->payload[24]);

        if (
            pad != 0
            || !pm_common_bytes_are_zero(&message->payload[32], 16)
            || which > PM_ITIMER_PROF
            || (flags != PM_ITIMER_GET
                && flags != PM_ITIMER_SET
                && flags != PM_ITIMER_ALARM)
            || (flags == PM_ITIMER_ALARM && which != PM_ITIMER_REAL)
            || (flags == PM_ITIMER_GET && (val_ns != 0 || int_ns != 0))
            || (flags == PM_ITIMER_ALARM && int_ns != 0)
            || val_ns > (uint64_t)INT64_MAX
            || int_ns > (uint64_t)INT64_MAX
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_TIMER) {
        uint32_t arg0 = read_u32_le(&message->payload[8]);
        uint32_t arg1 = read_u32_le(&message->payload[12]);
        uint64_t val_ns = pm_common_read_u64_le(&message->payload[16]);
        uint64_t int_ns = pm_common_read_u64_le(&message->payload[24]);

        if (!pm_common_bytes_are_zero(&message->payload[32], 16)) {
            return PM_PROTOCOL_MALFORMED;
        }
        if (flags == PM_TIMER_CREATE) {
            if (
                (arg0 != PM_CLOCK_REALTIME && arg0 != PM_CLOCK_MONOTONIC)
                || (arg1 != 0 && arg1 != TIMER_SIGEV_NONE
                    && !signal_is_valid(arg1))
                || val_ns != 0
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_TIMER_SETTIME) {
            if (
                arg0 == 0
                || arg0 > UINT16_MAX
                || (arg1 & ~PM_TIMER_ABSTIME) != 0
                || val_ns > (uint64_t)INT64_MAX
                || int_ns > (uint64_t)INT64_MAX
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == PM_TIMER_GETTIME
            || flags == PM_TIMER_GETOVERRUN
            || flags == PM_TIMER_DELETE
        ) {
            if (arg0 == 0 || arg0 > UINT16_MAX || arg1 != 0 || val_ns != 0 || int_ns != 0) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SIGRETURN) {
        uint64_t frame_sp = pm_common_read_u64_le(&message->payload[8]);

        if (
            flags != 0
            || frame_sp == 0
            || (frame_sp % 16U) != 0
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SHUTDOWN) {
        uint32_t sd_flags = read_u32_le(&message->payload[8]);
        uint32_t grace_ms = read_u32_le(&message->payload[12]);

        if (
            (flags != PM_SHUTDOWN_POWEROFF
                && flags != PM_SHUTDOWN_REBOOT
                && flags != PM_SHUTDOWN_HALT)
            || (sd_flags & ~PM_SHUTDOWN_FLAG_IMMEDIATE) != 0
            || grace_ms > PM_SHUTDOWN_GRACE_MAX_MS
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_SERVICE) {
        uint32_t grant = read_u32_le(&message->payload[8]);
        uint32_t req_size = read_u32_le(&message->payload[12]);
        uint32_t arg0 = read_u32_le(&message->payload[16]);
        uint32_t arg1 = read_u32_le(&message->payload[20]);

        if (!pm_common_bytes_are_zero(&message->payload[24], 24)) {
            return PM_PROTOCOL_MALFORMED;
        }
        if (flags == PM_SERVICE_OP_UP) {
            if (
                grant == 0
                || grant == GRANT_NONE
                || req_size < PM_SERVICE_UP_HEADER_SIZE + 4U
                || req_size > PM_SERVICE_UP_HEADER_SIZE
                    + PM_SERVICE_CMDLINE_MAX
                    + PM_SERVICE_HW_POLICY_SIZE
                || arg0 > 16U
                || arg1 > 1U
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SERVICE_OP_UPDATE) {
            if (
                grant == 0
                || grant == GRANT_NONE
                || req_size < PM_SERVICE_UP_HEADER_SIZE + 4U
                || req_size > PM_SERVICE_UP_HEADER_SIZE
                    + PM_SERVICE_CMDLINE_MAX
                    + PM_SERVICE_HW_POLICY_SIZE
                || (arg0 != 0U
                    && (arg0 < PM_SERVICE_LU_TIMEOUT_MIN_MS
                        || arg0 > PM_SERVICE_LU_TIMEOUT_MAX_MS))
                || arg1 != 0U
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (
            flags == PM_SERVICE_OP_DOWN
            || flags == PM_SERVICE_OP_RESTART
            || flags == PM_SERVICE_OP_QUERY
        ) {
            if (
                grant == 0
                || grant == GRANT_NONE
                || req_size == 0
                || req_size > 31U
                || arg0 != 0
                || arg1 != 0
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SERVICE_OP_LU_AWAIT) {
            if (
                ((req_size == 0U && grant != 0U)
                    || (req_size > 0U
                        && (req_size > PM_SERVICE_LU_STATE_MAX
                            || grant == 0U
                            || grant == GRANT_NONE)))
                || arg0 != 0U
                || arg1 != 0U
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SERVICE_OP_LU_HANDOFF) {
            if (
                ((req_size == 0U && grant != 0U)
                    || (req_size > 0U
                        && (req_size > PM_SERVICE_LU_STATE_MAX
                            || grant == 0U
                            || grant == GRANT_NONE)))
                || arg1 != 0U
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SERVICE_OP_LU_REFUSE) {
            if (grant != 0U || req_size != 0U || arg1 != 0U) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else if (flags == PM_SERVICE_OP_LU_COMMIT) {
            if (
                grant != 0U
                || req_size != 0U
                || arg0 > 1U
                || (arg0 == 1U && arg1 != 0U)
            ) {
                return PM_PROTOCOL_MALFORMED;
            }
        } else {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (
        message->type == PM_MESSAGE_SPAWN
        || message->type == PM_MESSAGE_EXEC
    ) {
        uint32_t request_size = read_u32_le(&message->payload[12]);
        bool is_fexec = (message->type == PM_MESSAGE_EXEC)
            && (flags == PM_EXEC_FLAG_FD);

        if (
            (!is_fexec && flags != 0)
            || request_size < SPAWN_REQUEST_SIZE_MIN
            || request_size > SPAWN_REQUEST_SIZE_MAX
            || (!is_fexec && !pm_common_bytes_are_zero(&message->payload[16], 32))
            || (is_fexec && !pm_common_bytes_are_zero(&message->payload[20], 28))
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (message->type == PM_MESSAGE_LOAD_INFO) {
        uint32_t grant = read_u32_le(&message->payload[8]);
        uint32_t req_size = read_u32_le(&message->payload[12]);

        if (
            (flags & ~PM_LOAD_INFO_FLAG_SYSCONF) != 0U
            || grant == 0
            || grant == GRANT_NONE
            || req_size != LOAD_INFO_SIZE
            || !pm_common_bytes_are_zero(&message->payload[16], 32)
        ) {
            return PM_PROTOCOL_MALFORMED;
        }
    } else if (
        (flags & ~PM_PROCESS_LIST_FLAG_SYSTEM) != 0
        || read_u32_le(&message->payload[12])
            != PM_PROCESS_LIST_BUFFER_SIZE
        || pm_common_read_u64_le(&message->payload[16]) != 0
        || !pm_common_bytes_are_zero(&message->payload[24], 24)
    ) {
        return PM_PROTOCOL_MALFORMED;
    }
    if (message->reply_token == 0) {
        return PM_PROTOCOL_INVARIANT;
    }

    pm_common_zero_bytes(&decoded, sizeof(decoded));
    decoded.type = message->type;
    decoded.flags = flags;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    if (message->type == PM_MESSAGE_EXIT) {
        decoded.exit_code = (int32_t)read_u32_le(
            &message->payload[8]
        );
    } else if (message->type == PM_MESSAGE_WAIT) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.grant = read_u32_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_GETRUSAGE) {
        decoded.grant = read_u32_le(&message->payload[8]);
    } else if (message->type == PM_MESSAGE_RLIMIT
               || message->type == PM_MESSAGE_SANDBOX) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_CONTAINER) {
        decoded.cred_a = read_u32_le(&message->payload[8]);
        decoded.cred_b = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_AFFINITY) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
    } else if (message->type == PM_MESSAGE_PRIORITY) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_arg1 = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
    } else if (message->type == PM_MESSAGE_PTRACE) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
        decoded.grant = read_u32_le(&message->payload[32]);
    } else if (message->type == PM_MESSAGE_SHUTDOWN) {
        decoded.time_arg0 = flags;
        decoded.flags = read_u32_le(&message->payload[8]);
        decoded.signal_number = read_u32_le(&message->payload[12]);
    } else if (message->type == PM_MESSAGE_SERVICE) {
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.request_size = read_u32_le(&message->payload[12]);
        decoded.time_arg0 = read_u32_le(&message->payload[16]);
        decoded.time_arg1 = read_u32_le(&message->payload[20]);
    } else if (message->type == PM_MESSAGE_KILL) {
        decoded.flags = 0;
        decoded.signal_number = flags;
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.target_scope = read_u32_le(&message->payload[16]);
    } else if (message->type == PM_MESSAGE_SETPGID) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
        decoded.secondary_id = pm_common_read_u64_le(&message->payload[16]);
    } else if (
        message->type == PM_MESSAGE_GETPGID
        || message->type == PM_MESSAGE_GETSID
        || message->type == PM_MESSAGE_TCSETPGRP
    ) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
    } else if (
        message->type == PM_MESSAGE_SETSID
        || message->type == PM_MESSAGE_TCGETPGRP
        || message->type == PM_MESSAGE_TIOCSCTTY
        || message->type == PM_MESSAGE_GETCRED
    ) {
        /* flags carries fd for TCGETPGRP and 0 for SETSID/GETCRED. */
    } else if (
        message->type == PM_MESSAGE_SETUID
        || message->type == PM_MESSAGE_SETGID
    ) {
        decoded.cred_a = read_u32_le(&message->payload[8]);
        decoded.cred_b = read_u32_le(&message->payload[12]);
        decoded.cred_c = read_u32_le(&message->payload[16]);
    } else if (message->type == PM_MESSAGE_GROUPS) {
        decoded.cred_count = read_u32_le(&message->payload[8]);
        for (size_t i = 0; i < decoded.cred_count; ++i) {
            decoded.cred_groups[i] = read_u32_le(&message->payload[12 + i * 4]);
        }
    } else if (
        message->type == PM_MESSAGE_CLOCK
        || message->type == PM_MESSAGE_NANOSLEEP
        || message->type == PM_MESSAGE_ITIMER
        || message->type == PM_MESSAGE_TIMER
    ) {
        decoded.time_arg0 = read_u32_le(&message->payload[8]);
        decoded.time_arg1 = read_u32_le(&message->payload[12]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_SIGACTION) {
        decoded.signal_number = flags;
        decoded.flags = read_u32_le(&message->payload[8]);
        decoded.signal_disposition = read_u32_le(&message->payload[12]);
        decoded.signal_handler_pc = pm_common_read_u64_le(&message->payload[16]);
        decoded.signal_restorer_pc = pm_common_read_u64_le(&message->payload[24]);
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[32]);
    } else if (
        message->type == PM_MESSAGE_SIGPROCMASK
        || message->type == PM_MESSAGE_SIGSUSPEND
    ) {
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[8]);
    } else if (message->type == PM_MESSAGE_SIGQUEUE) {
        decoded.signal_number = flags;
        decoded.exit_code = (int32_t)read_u32_le(&message->payload[8]);
        decoded.child_pid = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_SIGTIMEDWAIT) {
        decoded.signal_mask = pm_common_read_u64_le(&message->payload[8]);
        decoded.time_val0 = pm_common_read_u64_le(&message->payload[16]);
        decoded.time_val1 = pm_common_read_u64_le(&message->payload[24]);
    } else if (message->type == PM_MESSAGE_SIGRETURN) {
        decoded.child_pid = pm_common_read_u64_le(&message->payload[8]);
    } else if (message->type != PM_MESSAGE_FORK) {
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.request_size = read_u32_le(&message->payload[12]);
        if (message->type == PM_MESSAGE_EXEC && flags == PM_EXEC_FLAG_FD) {
            decoded.time_arg0 = read_u32_le(&message->payload[16]);
        }
    }
    pm_common_copy_bytes(request, &decoded, sizeof(*request));
    return PM_PROTOCOL_OK;
}

enum pm_model_error pm_build_result(
    uint32_t request_type,
    enum pm_result result,
    uint64_t child_pid,
    enum pm_exit_kind exit_kind,
    int32_t exit_code,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || (request_type & IPC_TYPE_KERNEL_MASK) != 0
        || request_type == PM_MESSAGE_PROCESS_LIST
        || !result_is_defined(result)
        || !exit_kind_is_defined(exit_kind)
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    if (result == PM_RESULT_OK) {
        if (request_type == PM_MESSAGE_WAIT) {
            if (
                (
                    child_pid == 0
                    && (
                        exit_kind != PM_EXIT_NONE
                        || exit_code != 0
                    )
                )
                || (
                    child_pid != 0
                    && exit_kind != PM_EXIT_NORMAL
                    && exit_kind != PM_EXIT_FAULT
                    && exit_kind != PM_EXIT_SIGNALED
                    && exit_kind != PM_EXIT_STOPPED
                    && exit_kind != PM_EXIT_CONTINUED
                )
            ) {
                return PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            request_type == PM_MESSAGE_KILL
            || request_type == PM_MESSAGE_SIGQUEUE
            || request_type == PM_MESSAGE_SETPGID
            || request_type == PM_MESSAGE_TCSETPGRP
            || request_type == PM_MESSAGE_TIOCSCTTY
            || request_type == PM_MESSAGE_SETUID
            || request_type == PM_MESSAGE_SETGID
            || request_type == PM_MESSAGE_GROUPS
            || request_type == PM_MESSAGE_SHUTDOWN
            || request_type == PM_MESSAGE_LOAD_INFO
            || request_type == PM_MESSAGE_CLOCK
            || request_type == PM_MESSAGE_NANOSLEEP
            || request_type == PM_MESSAGE_ITIMER
            || request_type == PM_MESSAGE_TIMER
        ) {
            if (child_pid != 0 || exit_kind != PM_EXIT_NONE || exit_code != 0) {
                return PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            request_type == PM_MESSAGE_GETPGID
            || request_type == PM_MESSAGE_GETSID
        ) {
            if (exit_kind != PM_EXIT_NONE || exit_code != 0) {
                return PM_MODEL_ERROR_ARGUMENT;
            }
        } else if (
            (request_type != PM_MESSAGE_SPAWN
                && request_type != PM_MESSAGE_FORK
                && request_type != PM_MESSAGE_SETSID
                && request_type != PM_MESSAGE_TCGETPGRP)
            || child_pid == 0
            || exit_kind != PM_EXIT_NONE
            || exit_code != 0
        ) {
            return PM_MODEL_ERROR_ARGUMENT;
        }
    } else if (
        child_pid != 0
        || exit_kind != PM_EXIT_NONE
        || exit_code != 0
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }

    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], request_type);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    pm_common_write_u64_le(&built.payload[16], child_pid);
    write_u32_le(&built.payload[24], (uint32_t)exit_kind);
    write_u32_le(&built.payload[28], (uint32_t)exit_code);
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_process_list_result(
    enum pm_result result,
    uint32_t record_count,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (
            result == PM_RESULT_OK
            && record_count > PM_PROCESS_RECORD_CAPACITY
        )
        || (
            result != PM_RESULT_OK
            && record_count != 0
        )
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(
        &built.payload[4],
        PM_MESSAGE_PROCESS_LIST
    );
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], record_count);
        write_u32_le(
            &built.payload[24],
            PM_PROCESS_RECORD_SIZE
        );
        write_u32_le(
            &built.payload[28],
            PM_PROCESS_RECORD_CAPACITY
        );
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_service_result_ex(
    enum pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    endpoint_t endpoint,
    uint32_t aux0,
    uint32_t aux1,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (message == NULL || !result_is_defined(result)) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_SERVICE);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], pid);
        built.payload[24] = rs_state;
        built.payload[25] = restart_count;
        built.payload[26] = max_restarts;
        built.payload[27] = state_policy;
        write_u32_le(&built.payload[28], instance_id);
        write_u32_le(&built.payload[32], endpoint);
        write_u32_le(&built.payload[36], aux0);
        write_u32_le(&built.payload[40], aux1);
    } else if (aux1 != 0U) {
        write_u32_le(&built.payload[40], aux1);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_service_result(
    enum pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    endpoint_t endpoint,
    struct ipc_message *message
)
{
    return pm_build_service_result_ex(
        result, pid, rs_state, restart_count, max_restarts,
        state_policy, instance_id, endpoint, 0U, 0U, message
    );
}

enum pm_model_error pm_build_sigaction_result(
    enum pm_result result,
    uint32_t old_flags,
    uint32_t old_disposition,
    uint64_t old_handler_pc,
    uint64_t old_restorer_pc,
    uint64_t old_mask,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != PM_RESULT_OK
            && (old_flags != 0 || old_disposition != 0 || old_handler_pc != 0
                || old_restorer_pc != 0 || old_mask != 0))
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_SIGACTION);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        write_u32_le(
            &built.payload[12],
            (old_flags & KSA_DEFINED_MASK) | ((old_disposition & UINT32_C(0xffff)) << 16)
        );
        pm_common_write_u64_le(&built.payload[16], old_handler_pc);
        pm_common_write_u64_le(&built.payload[24], old_restorer_pc);
        pm_common_write_u64_le(&built.payload[32], old_mask);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_sigprocmask_result(
    enum pm_result result,
    uint64_t old_mask,
    uint64_t pending_mask,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != PM_RESULT_OK && (old_mask != 0 || pending_mask != 0))
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_SIGPROCMASK);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        pm_common_write_u64_le(&built.payload[16], old_mask);
        pm_common_write_u64_le(&built.payload[24], pending_mask);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_sigwait_result(
    enum pm_result result,
    uint32_t signo,
    int32_t si_code,
    uint32_t si_pid,
    uint32_t si_uid,
    uint64_t si_value,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result != PM_RESULT_OK
            && (signo != 0 || si_code != 0 || si_pid != 0 || si_uid != 0 || si_value != 0))
        || (result == PM_RESULT_OK
            && (!signal_is_valid(signo) || !ksig_si_code_is_valid(si_code)))
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_SIGTIMEDWAIT);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        write_u32_le(&built.payload[12], signo);
        write_u32_le(&built.payload[16], (uint32_t)si_code);
        write_u32_le(&built.payload[20], si_pid);
        write_u32_le(&built.payload[24], si_uid);
        pm_common_write_u64_le(&built.payload[32], si_value);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_cred_result(
    enum pm_result result,
    uint32_t ngroups,
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result == PM_RESULT_OK && ngroups > PM_CRED_GROUPS_MAX)
        || (result != PM_RESULT_OK
            && (ngroups != 0 || ruid != 0 || euid != 0 || suid != 0
                || rgid != 0 || egid != 0 || sgid != 0))
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_GETCRED);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        write_u32_le(&built.payload[12], ngroups);
        write_u32_le(&built.payload[16], ruid);
        write_u32_le(&built.payload[20], euid);
        write_u32_le(&built.payload[24], suid);
        write_u32_le(&built.payload[28], rgid);
        write_u32_le(&built.payload[32], egid);
        write_u32_le(&built.payload[36], sgid);
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}

enum pm_model_error pm_build_groups_result(
    enum pm_result result,
    uint32_t ngroups,
    const uint32_t groups[PM_CRED_GROUPS_MAX],
    struct ipc_message *message
)
{
    struct ipc_message built;

    if (
        message == NULL
        || !result_is_defined(result)
        || (result == PM_RESULT_OK
            && (ngroups > PM_CRED_GROUPS_MAX || (ngroups > 0 && groups == NULL)))
        || (result != PM_RESULT_OK && ngroups != 0)
    ) {
        return PM_MODEL_ERROR_ARGUMENT;
    }
    pm_common_zero_bytes(&built, sizeof(built));
    built.type = PM_MESSAGE_RESULT;
    write_u32_le(&built.payload[0], PM_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], PM_MESSAGE_GROUPS);
    write_u32_le(&built.payload[8], (uint32_t)(int32_t)result);
    if (result == PM_RESULT_OK) {
        write_u32_le(&built.payload[12], ngroups);
        for (size_t i = 0; i < ngroups; ++i) {
            write_u32_le(&built.payload[16 + i * 4], groups[i]);
        }
    }
    pm_common_copy_bytes(message, &built, sizeof(*message));
    return PM_MODEL_OK;
}
