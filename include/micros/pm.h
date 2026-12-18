#ifndef MICROS_PM_H
#define MICROS_PM_H

#include <stddef.h>
#include <stdint.h>

#include "micros/load_info.h"

#include "micros/kernel_objects.h"

enum {
    MICROS_PM_PROTOCOL_VERSION = 1,
    MICROS_PM_PROCESS_CAPACITY = MICROS_PROCESS_CAPACITY,
    MICROS_PM_RESERVATION_VERSION = 1,
    MICROS_PM_RESERVATION_SIZE = 32,
    MICROS_PM_PREPARED_VERSION = 1,
    MICROS_PM_PREPARED_SIZE = 32,
    MICROS_PM_EXIT_BEGIN_VERSION = 1,
    MICROS_PM_EXIT_BEGIN_SIZE = 32,
    MICROS_PM_FAULT_EXIT_INFO_VERSION = 1,
    MICROS_PM_FAULT_EXIT_INFO_SIZE = 32,
    MICROS_PM_SIGNAL_RETURN_VERSION = 1,
    MICROS_PM_SIGNAL_RETURN_SIZE = 32,
    MICROS_PM_CLOCK_INFO_VERSION = 1,
    MICROS_PM_CLOCK_INFO_SIZE = 32,
    MICROS_PM_RUSAGE_SNAPSHOT_VERSION = 1,
    MICROS_PM_RUSAGE_SNAPSHOT_SIZE = 64,
    MICROS_PM_TRACE_MEM_MAX = 2048,
    MICROS_PM_CORE_LIMIT_DEFAULT = 65536,
    MICROS_PM_PROCESS_LIST_BUFFER_SIZE = 4096,
    MICROS_PM_PROCESS_RECORD_VERSION = 1,
    MICROS_PM_PROCESS_RECORD_SIZE = 64,
    MICROS_PM_PROCESS_RECORD_CAPACITY = 64,
    MICROS_PM_PROCESS_COMMAND_CAPACITY = 24,
    MICROS_CRED_UID_ROOT = 0,
    MICROS_CRED_GID_ROOT = 0,
    MICROS_CRED_GROUPS_MAX = 8,
};

#define MICROS_CRED_NO_CHANGE UINT32_C(0xffffffff)

#define MICROS_PM_MESSAGE_EXIT UINT32_C(0x00010001)
#define MICROS_PM_MESSAGE_WAIT UINT32_C(0x00010002)
#define MICROS_PM_MESSAGE_RESULT UINT32_C(0x00010003)
#define MICROS_PM_MESSAGE_SPAWN UINT32_C(0x00010004)
#define MICROS_PM_MESSAGE_PROCESS_LIST UINT32_C(0x00010005)
#define MICROS_PM_MESSAGE_EXEC UINT32_C(0x00010006)
#define MICROS_PM_MESSAGE_FORK UINT32_C(0x00010007)
#define MICROS_PM_MESSAGE_KILL UINT32_C(0x00010008)
#define MICROS_PM_MESSAGE_SIGACTION UINT32_C(0x00010009)
#define MICROS_PM_MESSAGE_SIGPROCMASK UINT32_C(0x0001000a)
#define MICROS_PM_MESSAGE_SIGSUSPEND UINT32_C(0x0001000b)
#define MICROS_PM_MESSAGE_SIGRETURN UINT32_C(0x0001000c)
#define MICROS_PM_MESSAGE_SETPGID UINT32_C(0x0001000d)
#define MICROS_PM_MESSAGE_GETPGID UINT32_C(0x0001000e)
#define MICROS_PM_MESSAGE_SETSID UINT32_C(0x0001000f)
#define MICROS_PM_MESSAGE_GETSID UINT32_C(0x00010010)
#define MICROS_PM_MESSAGE_TCGETPGRP UINT32_C(0x00010011)
#define MICROS_PM_MESSAGE_TCSETPGRP UINT32_C(0x00010012)
#define MICROS_PM_MESSAGE_GETCRED UINT32_C(0x00010013)
#define MICROS_PM_MESSAGE_SETUID UINT32_C(0x00010014)
#define MICROS_PM_MESSAGE_SETGID UINT32_C(0x00010015)
#define MICROS_PM_MESSAGE_GROUPS UINT32_C(0x00010016)
#define MICROS_PM_MESSAGE_CLOCK UINT32_C(0x00010017)
#define MICROS_PM_MESSAGE_NANOSLEEP UINT32_C(0x00010018)
#define MICROS_PM_MESSAGE_ITIMER UINT32_C(0x00010019)
#define MICROS_PM_MESSAGE_TIMER UINT32_C(0x0001001a)
#define MICROS_PM_MESSAGE_TIOCSCTTY UINT32_C(0x0001001b)
#define MICROS_PM_MESSAGE_GETRUSAGE UINT32_C(0x0001001c)
#define MICROS_PM_MESSAGE_RLIMIT UINT32_C(0x0001001d)
#define MICROS_PM_MESSAGE_PTRACE UINT32_C(0x0001001e)
#define MICROS_PM_MESSAGE_SHUTDOWN UINT32_C(0x0001001f)
#define MICROS_PM_MESSAGE_LOAD_INFO UINT32_C(0x00010020)
#define MICROS_PM_MESSAGE_SIGQUEUE UINT32_C(0x00010021)
#define MICROS_PM_MESSAGE_SIGTIMEDWAIT UINT32_C(0x00010022)
#define MICROS_PM_MESSAGE_PRIORITY UINT32_C(0x00010023)
#define MICROS_PM_MESSAGE_SERVICE UINT32_C(0x00010024)
#define MICROS_PM_MESSAGE_SANDBOX UINT32_C(0x00010025)
#define MICROS_PM_MESSAGE_CONTAINER UINT32_C(0x00010026)
#define MICROS_PM_MESSAGE_AFFINITY UINT32_C(0x00010027)
#define MICROS_PM_AFFINITY_GET UINT32_C(0)
#define MICROS_PM_AFFINITY_SET UINT32_C(1)
#define MICROS_PM_SERVICE_OP_UP UINT32_C(1)
#define MICROS_PM_SERVICE_OP_DOWN UINT32_C(2)
#define MICROS_PM_SERVICE_OP_RESTART UINT32_C(3)
#define MICROS_PM_SERVICE_OP_QUERY UINT32_C(4)
#define MICROS_PM_SERVICE_UP_HEADER_SIZE UINT32_C(40)
#define MICROS_PM_SERVICE_UP_HW_FLAG_PRESENT UINT8_C(0x01)
#define MICROS_PM_SERVICE_HW_POLICY_SIZE UINT32_C(40)
#define MICROS_PM_SUPERVISED_CAPACITY UINT32_C(12)
#define MICROS_PM_SERVICE_CMDLINE_MAX UINT32_C(256)
#define MICROS_PM_SERVICE_MAX_ARGC UINT32_C(16)
#define MICROS_PM_PRIO_GET UINT32_C(0)
#define MICROS_PM_PRIO_SET UINT32_C(1)
#define MICROS_PM_PRIO_PROCESS UINT32_C(0)
#define MICROS_PM_PRIO_PGRP UINT32_C(1)
#define MICROS_PM_PRIO_USER UINT32_C(2)
#define MICROS_PM_NICE_MIN (-20)
#define MICROS_PM_NICE_MAX 19
#define MICROS_PM_SIGWAIT_HAS_TIMEOUT UINT32_C(0x00000001)
#define MICROS_PM_SHUTDOWN_POWEROFF UINT32_C(1)
#define MICROS_PM_SHUTDOWN_REBOOT UINT32_C(2)
#define MICROS_PM_SHUTDOWN_HALT UINT32_C(3)
#define MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE UINT32_C(0x00000001)
#define MICROS_PM_SHUTDOWN_GRACE_DEFAULT_MS UINT32_C(200)
#define MICROS_PM_SHUTDOWN_GRACE_MAX_MS UINT32_C(5000)
#define MICROS_PM_RUSAGE_SELF UINT32_C(0)
#define MICROS_PM_RUSAGE_CHILDREN UINT32_C(1)
#define MICROS_PM_RLIMIT_GET UINT32_C(0)
#define MICROS_PM_RLIMIT_SET UINT32_C(1)
#define MICROS_PM_RLIMIT_CORE UINT32_C(0)
#define MICROS_PM_RLIMIT_NOFILE UINT32_C(1)
#define MICROS_PM_RLIMIT_STACK UINT32_C(2)
#define MICROS_PM_RLIMIT_AS UINT32_C(3)
#define MICROS_PM_RLIMIT_FSIZE UINT32_C(4)
#define MICROS_PM_RLIMIT_DATA UINT32_C(5)
#define MICROS_PM_RLIMIT_CPU UINT32_C(6)
#define MICROS_PM_RLIMIT_MAX MICROS_PM_RLIMIT_CPU
#define MICROS_PM_RLIMIT_COUNT UINT32_C(7)
#define MICROS_PM_RLIM_INFINITY UINT64_MAX
#define MICROS_PM_PTRACE_TRACEME UINT32_C(0)
#define MICROS_PM_PTRACE_ATTACH UINT32_C(1)
#define MICROS_PM_PTRACE_DETACH UINT32_C(2)
#define MICROS_PM_PTRACE_CONT UINT32_C(3)
#define MICROS_PM_PTRACE_KILL UINT32_C(4)
#define MICROS_PM_PTRACE_PEEKDATA UINT32_C(5)
#define MICROS_PM_PTRACE_PEEKTEXT UINT32_C(6)
#define MICROS_PM_PTRACE_POKEDATA UINT32_C(7)
#define MICROS_PM_PTRACE_POKETEXT UINT32_C(8)
#define MICROS_PM_PTRACE_GETREGS UINT32_C(9)
#define MICROS_PM_PTRACE_SETREGS UINT32_C(10)
#define MICROS_PM_PTRACE_SYSCALL UINT32_C(11)
#define MICROS_PM_PTRACE_SETOPTIONS UINT32_C(12)
#define MICROS_PM_PTRACE_GETEVENTMSG UINT32_C(13)
#define MICROS_PM_PTRACE_O_TRACESYSGOOD UINT64_C(0x00000001)
#define MICROS_PM_PTRACE_O_DEFINED_MASK MICROS_PM_PTRACE_O_TRACESYSGOOD
#define MICROS_PM_PTRACE_EVENT_NONE UINT64_C(0)
#define MICROS_PM_PTRACE_EVENT_SYSCALL_ENTRY UINT64_C(1)
#define MICROS_PM_PTRACE_EVENT_SYSCALL_EXIT UINT64_C(2)
#define MICROS_PM_TRACE_MEM_READ UINT32_C(0)
#define MICROS_PM_TRACE_MEM_WRITE_DATA UINT32_C(1)
#define MICROS_PM_TRACE_MEM_WRITE_TEXT UINT32_C(2)
#define MICROS_PM_EXIT_FLAG_COREDUMP INT32_C(0x80)
#define MICROS_CLOCK_REALTIME UINT32_C(0)
#define MICROS_CLOCK_MONOTONIC UINT32_C(1)
#define MICROS_CLOCK_PROCESS_CPUTIME_ID UINT32_C(2)
#define MICROS_CLOCK_THREAD_CPUTIME_ID UINT32_C(3)
#define MICROS_CLOCK_PID_TAG UINT32_C(0x40000000)
#define MICROS_CLOCK_THREAD_TAG UINT32_C(0x80000000)
#define MICROS_CLOCK_TAG_MASK UINT32_C(0xc0000000)
#define MICROS_CLOCK_ID_MASK UINT32_C(0x3fffffff)
#define MICROS_CLOCK_TIMEBASE_HZ UINT64_C(10000000)
#define MICROS_CLOCK_NS_PER_TICK UINT64_C(100)
#define MICROS_CLOCK_RESOLUTION_NS UINT64_C(100)
#define MICROS_CLOCK_NS_PER_SEC UINT64_C(1000000000)
#define MICROS_PM_CLOCK_GETTIME UINT32_C(1)
#define MICROS_PM_CLOCK_SETTIME UINT32_C(2)
#define MICROS_PM_CLOCK_GETRES UINT32_C(3)
#define MICROS_PM_CLOCK_GETCPUCLOCKID UINT32_C(4)
#define MICROS_TIMER_ABSTIME UINT32_C(1)
#define MICROS_TIMER_SIGEV_NONE UINT32_C(0x80000000)
#define MICROS_ITIMER_REAL UINT32_C(0)
#define MICROS_ITIMER_VIRTUAL UINT32_C(1)
#define MICROS_ITIMER_PROF UINT32_C(2)
#define MICROS_PM_ITIMER_GET UINT32_C(1)
#define MICROS_PM_ITIMER_SET UINT32_C(2)
#define MICROS_PM_ITIMER_ALARM UINT32_C(3)
#define MICROS_PM_TIMER_CREATE UINT32_C(1)
#define MICROS_PM_TIMER_SETTIME UINT32_C(2)
#define MICROS_PM_TIMER_GETTIME UINT32_C(3)
#define MICROS_PM_TIMER_GETOVERRUN UINT32_C(4)
#define MICROS_PM_TIMER_DELETE UINT32_C(5)
#define MICROS_PM_CRED_SET_UID UINT32_C(1)
#define MICROS_PM_CRED_SET_EUID UINT32_C(2)
#define MICROS_PM_CRED_SET_REUID UINT32_C(3)
#define MICROS_PM_CRED_SET_RESUID UINT32_C(4)
#define MICROS_PM_CRED_SET_GID UINT32_C(1)
#define MICROS_PM_CRED_SET_EGID UINT32_C(2)
#define MICROS_PM_CRED_SET_REGID UINT32_C(3)
#define MICROS_PM_CRED_SET_RESGID UINT32_C(4)
#define MICROS_PM_GROUPS_GET UINT32_C(0)
#define MICROS_PM_GROUPS_SET UINT32_C(1)
#define MICROS_PM_WAIT_NOHANG UINT32_C(0x00000001)
#define MICROS_PM_WAIT_UNTRACED UINT32_C(0x00000002)
#define MICROS_PM_WAIT_CONTINUED UINT32_C(0x00000004)
#define MICROS_PM_WAIT_PGID UINT32_C(0x00000008)
#define MICROS_PM_WAIT_RUSAGE UINT32_C(0x00000010)
#define MICROS_PM_WAIT_NOEXITED UINT32_C(0x00000020)
#define MICROS_PM_WAIT_NOWAIT UINT32_C(0x00000040)
#define MICROS_PM_WAIT_WAITID UINT32_C(0x00000080)
#define MICROS_PM_WAIT_DEFINED_MASK \
    (MICROS_PM_WAIT_NOHANG | MICROS_PM_WAIT_UNTRACED | MICROS_PM_WAIT_CONTINUED \
     | MICROS_PM_WAIT_PGID | MICROS_PM_WAIT_RUSAGE \
     | MICROS_PM_WAIT_NOEXITED | MICROS_PM_WAIT_NOWAIT | MICROS_PM_WAIT_WAITID)
#define MICROS_PM_EXEC_FLAG_FD UINT32_C(0x00000001)
#define MICROS_PM_KILL_TARGET_PID UINT32_C(0)
#define MICROS_PM_KILL_TARGET_PGID UINT32_C(1)
#define MICROS_PM_KILL_TARGET_ALL UINT32_C(2)
#define MICROS_PM_SIGACTION_QUERY_ONLY UINT32_C(0x80000000)
#define MICROS_PM_PROCESS_FLAG_REAPER UINT32_C(0x00000001)
#define MICROS_PM_PROCESS_FLAG_SERVICE UINT32_C(0x00000002)
#define MICROS_PM_PROCESS_FLAG_READY UINT32_C(0x00000004)
#define MICROS_PM_PROCESS_FLAG_TTY UINT32_C(0x00000008)
#define MICROS_PM_PROCESS_LIST_FLAG_SYSTEM UINT32_C(0x00000001)
#define MICROS_PM_LOAD_INFO_FLAG_SYSCONF UINT32_C(0x00000001)

enum micros_pm_result {
    MICROS_PM_RESULT_OK = 0,
    MICROS_PM_RESULT_BAD_TYPE = -1,
    MICROS_PM_RESULT_BAD_VERSION = -2,
    MICROS_PM_RESULT_MALFORMED = -3,
    MICROS_PM_RESULT_CALLER = -4,
    MICROS_PM_RESULT_STATE = -5,
    MICROS_PM_RESULT_BUSY = -6,
    MICROS_PM_RESULT_NO_CHILD = -7,
    MICROS_PM_RESULT_NO_SPACE = -8,
    MICROS_PM_RESULT_NOT_FOUND = -9,
    MICROS_PM_RESULT_ACCESS = -10,
    MICROS_PM_RESULT_EXECUTABLE = -11,
    MICROS_PM_RESULT_TOO_BIG = -12,
    MICROS_PM_RESULT_GRANT = -13,
    MICROS_PM_RESULT_IO = -14,
    MICROS_PM_RESULT_DESCRIPTOR = -15,
    MICROS_PM_RESULT_INTERRUPTED = -16,
    MICROS_PM_RESULT_NOT_TTY = -17,
    MICROS_PM_RESULT_AGAIN = -18,
    MICROS_PM_RESULT_DENIED = -19,
    MICROS_PM_RESULT_SANDBOX = -20,
};

enum micros_pm_exit_kind {
    MICROS_PM_EXIT_NONE = 0,
    MICROS_PM_EXIT_NORMAL = 1,
    MICROS_PM_EXIT_FAULT = 2,
    MICROS_PM_EXIT_SIGNALED = 3,
    MICROS_PM_EXIT_STOPPED = 4,
    MICROS_PM_EXIT_CONTINUED = 5,
};

enum micros_pm_process_public_state {
    MICROS_PM_PROCESS_PUBLIC_RUNNING = 1,
    MICROS_PM_PROCESS_PUBLIC_ZOMBIE = 2,
    MICROS_PM_PROCESS_PUBLIC_STOPPED = 3,
    MICROS_PM_PROCESS_PUBLIC_SLEEPING = 4,
};

enum micros_pm_control_command {
    MICROS_PM_CONTROL_RESERVE = 1,
    MICROS_PM_CONTROL_ABORT_RESERVED = 2,
    MICROS_PM_CONTROL_PREPARE_EXECUTION = 3,
    MICROS_PM_CONTROL_ABORT_PREPARED = 4,
    MICROS_PM_CONTROL_ACTIVATE = 5,
    MICROS_PM_CONTROL_EXIT_BEGIN = 6,
    MICROS_PM_CONTROL_EXIT_DETACH = 7,
    MICROS_PM_CONTROL_RELEASE_EXITED_PROCESS = 8,
    MICROS_PM_CONTROL_FAULT_DEQUEUE = 9,
    MICROS_PM_CONTROL_EXEC_BEGIN = 10,
    MICROS_PM_CONTROL_EXEC_FINISH = 11,
    MICROS_PM_CONTROL_PREPARE_FORK = 12,
    MICROS_PM_CONTROL_SIGNAL_STAGE = 13,
    MICROS_PM_CONTROL_SIGNAL_RETURN = 14,
    MICROS_PM_CONTROL_SIGNAL_STOP = 15,
    MICROS_PM_CONTROL_KILL_BEGIN = 16,
    MICROS_PM_CONTROL_CLOCK_READ = 17,
    MICROS_PM_CONTROL_TIMER_ARM = 18,
    MICROS_PM_CONTROL_RUSAGE_READ = 19,
    MICROS_PM_CONTROL_TRACE_REGS = 20,
    MICROS_PM_CONTROL_TRACE_MEM = 21,
    MICROS_PM_CONTROL_TRACE_RESUME = 22,
    MICROS_PM_CONTROL_SHUTDOWN = 23,
    MICROS_PM_CONTROL_QUERY_LOAD = 24,
    MICROS_PM_CONTROL_SYSTEM_SNAPSHOT = 25,
    MICROS_PM_CONTROL_SET_PRIORITY = 26,
    MICROS_PM_CONTROL_TRACE_SYSCALL = 27,
    MICROS_PM_CONTROL_SET_AFFINITY = 28,
    MICROS_PM_CONTROL_GET_AFFINITY = 29,
    MICROS_PM_CONTROL_SERVICE_REINCARNATE = 30,
};

struct micros_pm_process_handle {
    uint16_t slot;
    uint16_t reserved;
    uint32_t generation;
};

struct micros_pm_reservation_result {
    uint32_t version;
    uint32_t size;
    uint64_t transaction;
    uint64_t reserved[2];
};

struct micros_pm_prepared_result {
    uint32_t version;
    uint32_t size;
    uint64_t prepared_token;
    uint32_t endpoint;
    uint32_t reserved0;
    uint64_t reserved1;
};

struct micros_pm_exit_begin_result {
    uint32_t version;
    uint32_t size;
    uint64_t exit_token;
    uint64_t reserved[2];
};

struct micros_pm_fault_exit_info {
    uint32_t version;
    uint32_t size;
    uint32_t endpoint;
    uint32_t cause;
    uint64_t reserved[2];
};

enum {
    MICROS_PM_REINCARNATE_RESULT_VERSION = 1,
    MICROS_PM_REINCARNATE_RESULT_SIZE = 32,
};

struct micros_pm_reincarnate_result {
    uint32_t version;
    uint32_t size;
    uint32_t endpoint;
    uint32_t reserved0;
    uint64_t reserved1[2];
};

_Static_assert(
    sizeof(struct micros_pm_reincarnate_result) == MICROS_PM_REINCARNATE_RESULT_SIZE,
    "PM reincarnate result ABI must be 32 bytes"
);

struct micros_pm_clock_info {
    uint32_t version;
    uint32_t size;
    uint64_t monotonic_ns;
    uint64_t process_cpu_ns;
    uint64_t boot_ns;
};

struct micros_pm_rusage_snapshot {
    uint32_t version;
    uint32_t size;
    uint64_t utime_ns;
    uint64_t stime_ns;
    uint64_t maxrss_kib;
    uint64_t minflt;
    uint64_t majflt;
    uint64_t nvcsw;
    uint64_t nivcsw;
};

_Static_assert(
    sizeof(struct micros_pm_rusage_snapshot) == MICROS_PM_RUSAGE_SNAPSHOT_SIZE,
    "PM rusage snapshot ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_rusage_snapshot, version) == 0
        && offsetof(struct micros_pm_rusage_snapshot, size) == 4
        && offsetof(struct micros_pm_rusage_snapshot, utime_ns) == 8
        && offsetof(struct micros_pm_rusage_snapshot, stime_ns) == 16
        && offsetof(struct micros_pm_rusage_snapshot, maxrss_kib) == 24
        && offsetof(struct micros_pm_rusage_snapshot, minflt) == 32
        && offsetof(struct micros_pm_rusage_snapshot, majflt) == 40
        && offsetof(struct micros_pm_rusage_snapshot, nvcsw) == 48
        && offsetof(struct micros_pm_rusage_snapshot, nivcsw) == 56,
    "PM rusage snapshot offsets changed"
);

_Static_assert(
    sizeof(struct micros_pm_clock_info) == MICROS_PM_CLOCK_INFO_SIZE,
    "PM clock info ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_clock_info, version) == 0
        && offsetof(struct micros_pm_clock_info, size) == 4
        && offsetof(struct micros_pm_clock_info, monotonic_ns) == 8
        && offsetof(struct micros_pm_clock_info, process_cpu_ns) == 16
        && offsetof(struct micros_pm_clock_info, boot_ns) == 24,
    "PM clock info offsets changed"
);

_Static_assert(
    sizeof(struct micros_pm_fault_exit_info) == MICROS_PM_FAULT_EXIT_INFO_SIZE,
    "PM fault-exit info ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_fault_exit_info, version) == 0
        && offsetof(struct micros_pm_fault_exit_info, size) == 4
        && offsetof(struct micros_pm_fault_exit_info, endpoint) == 8
        && offsetof(struct micros_pm_fault_exit_info, cause) == 12
        && offsetof(struct micros_pm_fault_exit_info, reserved) == 16,
    "PM fault-exit info offsets changed"
);

struct micros_pm_process_snapshot_record {
    uint32_t version;
    uint32_t size;
    uint32_t state;
    uint32_t flags;
    uint64_t pid;
    uint64_t parent_pid;
    uint32_t command_length;
    uint32_t reserved;
    uint8_t command[MICROS_PM_PROCESS_COMMAND_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_pm_process_handle) == 8,
    "PM process handle ABI changed"
);
_Static_assert(
    sizeof(struct micros_pm_process_snapshot_record)
        == MICROS_PM_PROCESS_RECORD_SIZE,
    "PM process snapshot record ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_process_snapshot_record, version) == 0
        && offsetof(struct micros_pm_process_snapshot_record, size) == 4
        && offsetof(struct micros_pm_process_snapshot_record, state) == 8
        && offsetof(struct micros_pm_process_snapshot_record, flags) == 12
        && offsetof(struct micros_pm_process_snapshot_record, pid) == 16
        && offsetof(
            struct micros_pm_process_snapshot_record,
            parent_pid
        ) == 24
        && offsetof(
            struct micros_pm_process_snapshot_record,
            command_length
        ) == 32
        && offsetof(
            struct micros_pm_process_snapshot_record,
            reserved
        ) == 36
        && offsetof(
            struct micros_pm_process_snapshot_record,
            command
        ) == 40,
    "PM process snapshot record offsets changed"
);
_Static_assert(
    offsetof(struct micros_pm_process_handle, slot) == 0
        && offsetof(struct micros_pm_process_handle, reserved) == 2
        && offsetof(struct micros_pm_process_handle, generation) == 4,
    "PM process handle offsets changed"
);
_Static_assert(
    sizeof(struct micros_pm_reservation_result)
        == MICROS_PM_RESERVATION_SIZE,
    "PM reservation result ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_reservation_result, version) == 0
        && offsetof(struct micros_pm_reservation_result, size) == 4
        && offsetof(
            struct micros_pm_reservation_result,
            transaction
        ) == 8
        && offsetof(
            struct micros_pm_reservation_result,
            reserved
        ) == 16,
    "PM reservation result offsets changed"
);
_Static_assert(
    sizeof(struct micros_pm_prepared_result) == MICROS_PM_PREPARED_SIZE,
    "PM prepared result ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_prepared_result, version) == 0
        && offsetof(struct micros_pm_prepared_result, size) == 4
        && offsetof(
            struct micros_pm_prepared_result,
            prepared_token
        ) == 8
        && offsetof(struct micros_pm_prepared_result, endpoint) == 16
        && offsetof(struct micros_pm_prepared_result, reserved0) == 20
        && offsetof(struct micros_pm_prepared_result, reserved1) == 24,
    "PM prepared result offsets changed"
);
_Static_assert(
    sizeof(struct micros_pm_exit_begin_result)
        == MICROS_PM_EXIT_BEGIN_SIZE,
    "PM exit-begin result ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_exit_begin_result, version) == 0
        && offsetof(struct micros_pm_exit_begin_result, size) == 4
        && offsetof(
            struct micros_pm_exit_begin_result,
            exit_token
        ) == 8
        && offsetof(
            struct micros_pm_exit_begin_result,
            reserved
        ) == 16,
    "PM exit-begin result offsets changed"
);

enum {
    MICROS_PM_SYSTEM_RECORD_VERSION = 1,
    MICROS_PM_SYSTEM_RECORD_SIZE = 64,
    MICROS_PM_SYSTEM_COMMAND_CAPACITY = 16,
};

struct micros_pm_system_snapshot_record {
    uint32_t version;
    uint32_t size;
    uint32_t state;
    uint32_t flags;
    uint32_t pid;
    uint32_t ppid;
    uint32_t pgid;
    uint32_t uid;
    uint32_t endpoint;
    uint8_t priority;
    uint8_t thread_count;
    uint8_t profile;
    uint8_t command_length;
    uint32_t cpu_ms;
    uint32_t rss_kib;
    uint8_t command[MICROS_PM_SYSTEM_COMMAND_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_pm_system_snapshot_record) == MICROS_PM_SYSTEM_RECORD_SIZE,
    "PM system snapshot record ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_system_snapshot_record, command) == 48,
    "PM system snapshot record command offset changed"
);

#endif
