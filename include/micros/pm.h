#ifndef PM_H
#define PM_H

#include <stddef.h>
#include <stdint.h>

#include "micros/load_info.h"

#include "micros/kernel_objects.h"

enum {
    PM_PROTOCOL_VERSION = 1,
    PM_PROCESS_CAPACITY = PROCESS_CAPACITY,
    PM_RESERVATION_VERSION = 1,
    PM_RESERVATION_SIZE = 32,
    PM_PREPARED_VERSION = 1,
    PM_PREPARED_SIZE = 32,
    PM_EXIT_BEGIN_VERSION = 1,
    PM_EXIT_BEGIN_SIZE = 32,
    PM_FAULT_EXIT_INFO_VERSION = 1,
    PM_FAULT_EXIT_INFO_SIZE = 32,
    PM_SIGNAL_RETURN_VERSION = 1,
    PM_SIGNAL_RETURN_SIZE = 32,
    PM_CLOCK_INFO_VERSION = 1,
    PM_CLOCK_INFO_SIZE = 32,
    PM_RUSAGE_SNAPSHOT_VERSION = 1,
    PM_RUSAGE_SNAPSHOT_SIZE = 64,
    PM_TRACE_MEM_MAX = 2048,
    PM_CORE_LIMIT_DEFAULT = 65536,
    PM_PROCESS_LIST_BUFFER_SIZE = 4096,
    PM_PROCESS_RECORD_VERSION = 1,
    PM_PROCESS_RECORD_SIZE = 64,
    PM_PROCESS_RECORD_CAPACITY = 64,
    PM_PROCESS_COMMAND_CAPACITY = 24,
    PM_CRED_UID_ROOT = 0,
    PM_CRED_GID_ROOT = 0,
    PM_CRED_GROUPS_MAX = 8,
};

#define PM_CRED_NO_CHANGE UINT32_C(0xffffffff)

#define PM_MESSAGE_EXIT UINT32_C(0x00010001)
#define PM_MESSAGE_WAIT UINT32_C(0x00010002)
#define PM_MESSAGE_RESULT UINT32_C(0x00010003)
#define PM_MESSAGE_SPAWN UINT32_C(0x00010004)
#define PM_MESSAGE_PROCESS_LIST UINT32_C(0x00010005)
#define PM_MESSAGE_EXEC UINT32_C(0x00010006)
#define PM_MESSAGE_FORK UINT32_C(0x00010007)
#define PM_MESSAGE_KILL UINT32_C(0x00010008)
#define PM_MESSAGE_SIGACTION UINT32_C(0x00010009)
#define PM_MESSAGE_SIGPROCMASK UINT32_C(0x0001000a)
#define PM_MESSAGE_SIGSUSPEND UINT32_C(0x0001000b)
#define PM_MESSAGE_SIGRETURN UINT32_C(0x0001000c)
#define PM_MESSAGE_SETPGID UINT32_C(0x0001000d)
#define PM_MESSAGE_GETPGID UINT32_C(0x0001000e)
#define PM_MESSAGE_SETSID UINT32_C(0x0001000f)
#define PM_MESSAGE_GETSID UINT32_C(0x00010010)
#define PM_MESSAGE_TCGETPGRP UINT32_C(0x00010011)
#define PM_MESSAGE_TCSETPGRP UINT32_C(0x00010012)
#define PM_MESSAGE_GETCRED UINT32_C(0x00010013)
#define PM_MESSAGE_SETUID UINT32_C(0x00010014)
#define PM_MESSAGE_SETGID UINT32_C(0x00010015)
#define PM_MESSAGE_GROUPS UINT32_C(0x00010016)
#define PM_MESSAGE_CLOCK UINT32_C(0x00010017)
#define PM_MESSAGE_NANOSLEEP UINT32_C(0x00010018)
#define PM_MESSAGE_ITIMER UINT32_C(0x00010019)
#define PM_MESSAGE_TIMER UINT32_C(0x0001001a)
#define PM_MESSAGE_TIOCSCTTY UINT32_C(0x0001001b)
#define PM_MESSAGE_GETRUSAGE UINT32_C(0x0001001c)
#define PM_MESSAGE_RLIMIT UINT32_C(0x0001001d)
#define PM_MESSAGE_PTRACE UINT32_C(0x0001001e)
#define PM_MESSAGE_SHUTDOWN UINT32_C(0x0001001f)
#define PM_MESSAGE_LOAD_INFO UINT32_C(0x00010020)
#define PM_MESSAGE_SIGQUEUE UINT32_C(0x00010021)
#define PM_MESSAGE_SIGTIMEDWAIT UINT32_C(0x00010022)
#define PM_MESSAGE_PRIORITY UINT32_C(0x00010023)
#define PM_MESSAGE_SERVICE UINT32_C(0x00010024)
#define PM_MESSAGE_SANDBOX UINT32_C(0x00010025)
#define PM_MESSAGE_CONTAINER UINT32_C(0x00010026)
#define PM_MESSAGE_AFFINITY UINT32_C(0x00010027)
#define PM_AFFINITY_GET UINT32_C(0)
#define PM_AFFINITY_SET UINT32_C(1)
#define PM_SERVICE_OP_UP UINT32_C(1)
#define PM_SERVICE_OP_DOWN UINT32_C(2)
#define PM_SERVICE_OP_RESTART UINT32_C(3)
#define PM_SERVICE_OP_QUERY UINT32_C(4)
#define PM_SERVICE_OP_UPDATE UINT32_C(5)
#define PM_SERVICE_OP_LU_AWAIT UINT32_C(6)
#define PM_SERVICE_OP_LU_HANDOFF UINT32_C(7)
#define PM_SERVICE_OP_LU_REFUSE UINT32_C(8)
#define PM_SERVICE_OP_LU_COMMIT UINT32_C(9)
#define PM_SERVICE_UP_HEADER_SIZE UINT32_C(40)
#define PM_SERVICE_UP_HW_FLAG_PRESENT UINT8_C(0x01)
#define PM_SERVICE_LU_FLAG_STATELESS UINT8_C(0x01)
#define PM_SERVICE_LU_STATE_MAX UINT32_C(4096)
#define PM_SERVICE_LU_TIMEOUT_MIN_MS UINT32_C(100)
#define PM_SERVICE_LU_TIMEOUT_DEFAULT_MS UINT32_C(5000)
#define PM_SERVICE_LU_TIMEOUT_MAX_MS UINT32_C(30000)
#define PM_SERVICE_HW_POLICY_SIZE UINT32_C(40)
#define PM_SUPERVISED_CAPACITY UINT32_C(12)
#define PM_SERVICE_CMDLINE_MAX UINT32_C(256)
#define PM_SERVICE_MAX_ARGC UINT32_C(16)

enum pm_lu_outcome {
    PM_LU_OUTCOME_NONE = 0,
    PM_LU_OUTCOME_COMMITTED = 1,
    PM_LU_OUTCOME_ROLLBACK = 2,
};

enum pm_lu_abort_reason {
    PM_LU_ABORT_NONE = 0,
    PM_LU_ABORT_SPAWN_FAILED = 1,
    PM_LU_ABORT_CANDIDATE_DIED = 2,
    PM_LU_ABORT_REFUSED = 3,
    PM_LU_ABORT_REJECTED = 4,
    PM_LU_ABORT_TIMEOUT = 5,
    PM_LU_ABORT_STATE_TOO_BIG = 6,
    PM_LU_ABORT_GRANT = 7,
    PM_LU_ABORT_RS_BACKEND = 8,
    PM_LU_ABORT_OLD_DIED = 9,
    PM_LU_ABORT_SHUTDOWN = 10,
};
#define PM_PRIO_GET UINT32_C(0)
#define PM_PRIO_SET UINT32_C(1)
#define PM_PRIO_PROCESS UINT32_C(0)
#define PM_PRIO_PGRP UINT32_C(1)
#define PM_PRIO_USER UINT32_C(2)
#define PM_NICE_MIN (-20)
#define PM_NICE_MAX 19
#define PM_SIGWAIT_HAS_TIMEOUT UINT32_C(0x00000001)
#define PM_SHUTDOWN_POWEROFF UINT32_C(1)
#define PM_SHUTDOWN_REBOOT UINT32_C(2)
#define PM_SHUTDOWN_HALT UINT32_C(3)
#define PM_SHUTDOWN_FLAG_IMMEDIATE UINT32_C(0x00000001)
#define PM_SHUTDOWN_GRACE_DEFAULT_MS UINT32_C(200)
#define PM_SHUTDOWN_GRACE_MAX_MS UINT32_C(5000)
#define PM_RUSAGE_SELF UINT32_C(0)
#define PM_RUSAGE_CHILDREN UINT32_C(1)
#define PM_RLIMIT_GET UINT32_C(0)
#define PM_RLIMIT_SET UINT32_C(1)
#define PM_RLIMIT_CORE UINT32_C(0)
#define PM_RLIMIT_NOFILE UINT32_C(1)
#define PM_RLIMIT_STACK UINT32_C(2)
#define PM_RLIMIT_AS UINT32_C(3)
#define PM_RLIMIT_FSIZE UINT32_C(4)
#define PM_RLIMIT_DATA UINT32_C(5)
#define PM_RLIMIT_CPU UINT32_C(6)
#define PM_RLIMIT_MAX PM_RLIMIT_CPU
#define PM_RLIMIT_COUNT UINT32_C(7)
#define PM_RLIM_INFINITY UINT64_MAX
#define PM_PTRACE_TRACEME UINT32_C(0)
#define PM_PTRACE_ATTACH UINT32_C(1)
#define PM_PTRACE_DETACH UINT32_C(2)
#define PM_PTRACE_CONT UINT32_C(3)
#define PM_PTRACE_KILL UINT32_C(4)
#define PM_PTRACE_PEEKDATA UINT32_C(5)
#define PM_PTRACE_PEEKTEXT UINT32_C(6)
#define PM_PTRACE_POKEDATA UINT32_C(7)
#define PM_PTRACE_POKETEXT UINT32_C(8)
#define PM_PTRACE_GETREGS UINT32_C(9)
#define PM_PTRACE_SETREGS UINT32_C(10)
#define PM_PTRACE_SYSCALL UINT32_C(11)
#define PM_PTRACE_SETOPTIONS UINT32_C(12)
#define PM_PTRACE_GETEVENTMSG UINT32_C(13)
#define PM_PTRACE_O_TRACESYSGOOD UINT64_C(0x00000001)
#define PM_PTRACE_O_DEFINED_MASK PM_PTRACE_O_TRACESYSGOOD
#define PM_PTRACE_EVENT_NONE UINT64_C(0)
#define PM_PTRACE_EVENT_SYSCALL_ENTRY UINT64_C(1)
#define PM_PTRACE_EVENT_SYSCALL_EXIT UINT64_C(2)
#define PM_TRACE_MEM_READ UINT32_C(0)
#define PM_TRACE_MEM_WRITE_DATA UINT32_C(1)
#define PM_TRACE_MEM_WRITE_TEXT UINT32_C(2)
#define PM_EXIT_FLAG_COREDUMP INT32_C(0x80)
#define PM_CLOCK_REALTIME UINT32_C(0)
#define PM_CLOCK_MONOTONIC UINT32_C(1)
#define PM_CLOCK_PROCESS_CPUTIME_ID UINT32_C(2)
#define PM_CLOCK_THREAD_CPUTIME_ID UINT32_C(3)
#define PM_CLOCK_PID_TAG UINT32_C(0x40000000)
#define PM_CLOCK_THREAD_TAG UINT32_C(0x80000000)
#define PM_CLOCK_TAG_MASK UINT32_C(0xc0000000)
#define PM_CLOCK_ID_MASK UINT32_C(0x3fffffff)
#define PM_CLOCK_TIMEBASE_HZ UINT64_C(10000000)
#define PM_CLOCK_NS_PER_TICK UINT64_C(100)
#define PM_CLOCK_RESOLUTION_NS UINT64_C(100)
#define PM_CLOCK_NS_PER_SEC UINT64_C(1000000000)
#define PM_CLOCK_GETTIME UINT32_C(1)
#define PM_CLOCK_SETTIME UINT32_C(2)
#define PM_CLOCK_GETRES UINT32_C(3)
#define PM_CLOCK_GETCPUCLOCKID UINT32_C(4)
#define PM_TIMER_ABSTIME UINT32_C(1)
#define TIMER_SIGEV_NONE UINT32_C(0x80000000)
#define PM_ITIMER_REAL UINT32_C(0)
#define PM_ITIMER_VIRTUAL UINT32_C(1)
#define PM_ITIMER_PROF UINT32_C(2)
#define PM_ITIMER_GET UINT32_C(1)
#define PM_ITIMER_SET UINT32_C(2)
#define PM_ITIMER_ALARM UINT32_C(3)
#define PM_TIMER_CREATE UINT32_C(1)
#define PM_TIMER_SETTIME UINT32_C(2)
#define PM_TIMER_GETTIME UINT32_C(3)
#define PM_TIMER_GETOVERRUN UINT32_C(4)
#define PM_TIMER_DELETE UINT32_C(5)
#define PM_CRED_SET_UID UINT32_C(1)
#define PM_CRED_SET_EUID UINT32_C(2)
#define PM_CRED_SET_REUID UINT32_C(3)
#define PM_CRED_SET_RESUID UINT32_C(4)
#define PM_CRED_SET_GID UINT32_C(1)
#define PM_CRED_SET_EGID UINT32_C(2)
#define PM_CRED_SET_REGID UINT32_C(3)
#define PM_CRED_SET_RESGID UINT32_C(4)
#define PM_GROUPS_GET UINT32_C(0)
#define PM_GROUPS_SET UINT32_C(1)
#define PM_WAIT_NOHANG UINT32_C(0x00000001)
#define PM_WAIT_UNTRACED UINT32_C(0x00000002)
#define PM_WAIT_CONTINUED UINT32_C(0x00000004)
#define PM_WAIT_PGID UINT32_C(0x00000008)
#define PM_WAIT_RUSAGE UINT32_C(0x00000010)
#define PM_WAIT_NOEXITED UINT32_C(0x00000020)
#define PM_WAIT_NOWAIT UINT32_C(0x00000040)
#define PM_WAIT_WAITID UINT32_C(0x00000080)
#define PM_WAIT_DEFINED_MASK \
    (PM_WAIT_NOHANG | PM_WAIT_UNTRACED | PM_WAIT_CONTINUED \
     | PM_WAIT_PGID | PM_WAIT_RUSAGE \
     | PM_WAIT_NOEXITED | PM_WAIT_NOWAIT | PM_WAIT_WAITID)
#define PM_EXEC_FLAG_FD UINT32_C(0x00000001)
#define PM_KILL_TARGET_PID UINT32_C(0)
#define PM_KILL_TARGET_PGID UINT32_C(1)
#define PM_KILL_TARGET_ALL UINT32_C(2)
#define PM_SIGACTION_QUERY_ONLY UINT32_C(0x80000000)
#define PM_PROCESS_FLAG_REAPER UINT32_C(0x00000001)
#define PM_PROCESS_FLAG_SERVICE UINT32_C(0x00000002)
#define PM_PROCESS_FLAG_READY UINT32_C(0x00000004)
#define PM_PROCESS_FLAG_TTY UINT32_C(0x00000008)
#define PM_PROCESS_LIST_FLAG_SYSTEM UINT32_C(0x00000001)
#define PM_LOAD_INFO_FLAG_SYSCONF UINT32_C(0x00000001)

enum pm_result {
    PM_RESULT_OK = 0,
    PM_RESULT_BAD_TYPE = -1,
    PM_RESULT_BAD_VERSION = -2,
    PM_RESULT_MALFORMED = -3,
    PM_RESULT_CALLER = -4,
    PM_RESULT_STATE = -5,
    PM_RESULT_BUSY = -6,
    PM_RESULT_NO_CHILD = -7,
    PM_RESULT_NO_SPACE = -8,
    PM_RESULT_NOT_FOUND = -9,
    PM_RESULT_ACCESS = -10,
    PM_RESULT_EXECUTABLE = -11,
    PM_RESULT_TOO_BIG = -12,
    PM_RESULT_GRANT = -13,
    PM_RESULT_IO = -14,
    PM_RESULT_DESCRIPTOR = -15,
    PM_RESULT_INTERRUPTED = -16,
    PM_RESULT_NOT_TTY = -17,
    PM_RESULT_AGAIN = -18,
    PM_RESULT_DENIED = -19,
    PM_RESULT_SANDBOX = -20,
};

enum pm_exit_kind {
    PM_EXIT_NONE = 0,
    PM_EXIT_NORMAL = 1,
    PM_EXIT_FAULT = 2,
    PM_EXIT_SIGNALED = 3,
    PM_EXIT_STOPPED = 4,
    PM_EXIT_CONTINUED = 5,
};

enum pm_process_public_state {
    PM_PROCESS_PUBLIC_RUNNING = 1,
    PM_PROCESS_PUBLIC_ZOMBIE = 2,
    PM_PROCESS_PUBLIC_STOPPED = 3,
    PM_PROCESS_PUBLIC_SLEEPING = 4,
};

enum pm_control_command {
    PM_CONTROL_RESERVE = 1,
    PM_CONTROL_ABORT_RESERVED = 2,
    PM_CONTROL_PREPARE_EXECUTION = 3,
    PM_CONTROL_ABORT_PREPARED = 4,
    PM_CONTROL_ACTIVATE = 5,
    PM_CONTROL_EXIT_BEGIN = 6,
    PM_CONTROL_EXIT_DETACH = 7,
    PM_CONTROL_RELEASE_EXITED_PROCESS = 8,
    PM_CONTROL_FAULT_DEQUEUE = 9,
    PM_CONTROL_EXEC_BEGIN = 10,
    PM_CONTROL_EXEC_FINISH = 11,
    PM_CONTROL_PREPARE_FORK = 12,
    PM_CONTROL_SIGNAL_STAGE = 13,
    PM_CONTROL_SIGNAL_RETURN = 14,
    PM_CONTROL_SIGNAL_STOP = 15,
    PM_CONTROL_KILL_BEGIN = 16,
    PM_CONTROL_CLOCK_READ = 17,
    PM_CONTROL_TIMER_ARM = 18,
    PM_CONTROL_RUSAGE_READ = 19,
    PM_CONTROL_TRACE_REGS = 20,
    PM_CONTROL_TRACE_MEM = 21,
    PM_CONTROL_TRACE_RESUME = 22,
    PM_CONTROL_SHUTDOWN = 23,
    PM_CONTROL_QUERY_LOAD = 24,
    PM_CONTROL_SYSTEM_SNAPSHOT = 25,
    PM_CONTROL_SET_PRIORITY = 26,
    PM_CONTROL_TRACE_SYSCALL = 27,
    PM_CONTROL_SET_AFFINITY = 28,
    PM_CONTROL_GET_AFFINITY = 29,
    PM_CONTROL_SERVICE_REINCARNATE = 30,
};

struct pm_process_handle {
    uint16_t slot;
    uint16_t reserved;
    uint32_t generation;
};

struct pm_reservation_result {
    uint32_t version;
    uint32_t size;
    uint64_t transaction;
    uint64_t reserved[2];
};

struct pm_prepared_result {
    uint32_t version;
    uint32_t size;
    uint64_t prepared_token;
    uint32_t endpoint;
    uint32_t reserved0;
    uint64_t reserved1;
};

struct pm_exit_begin_result {
    uint32_t version;
    uint32_t size;
    uint64_t exit_token;
    uint64_t reserved[2];
};

struct pm_fault_exit_info {
    uint32_t version;
    uint32_t size;
    uint32_t endpoint;
    uint32_t cause;
    uint64_t reserved[2];
};

enum {
    PM_REINCARNATE_RESULT_VERSION = 1,
    PM_REINCARNATE_RESULT_SIZE = 32,
};

struct pm_reincarnate_result {
    uint32_t version;
    uint32_t size;
    uint32_t endpoint;
    uint32_t reserved0;
    uint64_t reserved1[2];
};

_Static_assert(
    sizeof(struct pm_reincarnate_result) == PM_REINCARNATE_RESULT_SIZE,
    "PM reincarnate result ABI must be 32 bytes"
);

struct pm_clock_info {
    uint32_t version;
    uint32_t size;
    uint64_t monotonic_ns;
    uint64_t process_cpu_ns;
    uint64_t boot_ns;
};

struct pm_rusage_snapshot {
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
    sizeof(struct pm_rusage_snapshot) == PM_RUSAGE_SNAPSHOT_SIZE,
    "PM rusage snapshot ABI changed"
);
_Static_assert(
    offsetof(struct pm_rusage_snapshot, version) == 0
        && offsetof(struct pm_rusage_snapshot, size) == 4
        && offsetof(struct pm_rusage_snapshot, utime_ns) == 8
        && offsetof(struct pm_rusage_snapshot, stime_ns) == 16
        && offsetof(struct pm_rusage_snapshot, maxrss_kib) == 24
        && offsetof(struct pm_rusage_snapshot, minflt) == 32
        && offsetof(struct pm_rusage_snapshot, majflt) == 40
        && offsetof(struct pm_rusage_snapshot, nvcsw) == 48
        && offsetof(struct pm_rusage_snapshot, nivcsw) == 56,
    "PM rusage snapshot offsets changed"
);

_Static_assert(
    sizeof(struct pm_clock_info) == PM_CLOCK_INFO_SIZE,
    "PM clock info ABI changed"
);
_Static_assert(
    offsetof(struct pm_clock_info, version) == 0
        && offsetof(struct pm_clock_info, size) == 4
        && offsetof(struct pm_clock_info, monotonic_ns) == 8
        && offsetof(struct pm_clock_info, process_cpu_ns) == 16
        && offsetof(struct pm_clock_info, boot_ns) == 24,
    "PM clock info offsets changed"
);

_Static_assert(
    sizeof(struct pm_fault_exit_info) == PM_FAULT_EXIT_INFO_SIZE,
    "PM fault-exit info ABI changed"
);
_Static_assert(
    offsetof(struct pm_fault_exit_info, version) == 0
        && offsetof(struct pm_fault_exit_info, size) == 4
        && offsetof(struct pm_fault_exit_info, endpoint) == 8
        && offsetof(struct pm_fault_exit_info, cause) == 12
        && offsetof(struct pm_fault_exit_info, reserved) == 16,
    "PM fault-exit info offsets changed"
);

struct pm_process_snapshot_record {
    uint32_t version;
    uint32_t size;
    uint32_t state;
    uint32_t flags;
    uint64_t pid;
    uint64_t parent_pid;
    uint32_t command_length;
    uint32_t reserved;
    uint8_t command[PM_PROCESS_COMMAND_CAPACITY];
};

_Static_assert(
    sizeof(struct pm_process_handle) == 8,
    "PM process handle ABI changed"
);
_Static_assert(
    sizeof(struct pm_process_snapshot_record)
        == PM_PROCESS_RECORD_SIZE,
    "PM process snapshot record ABI changed"
);
_Static_assert(
    offsetof(struct pm_process_snapshot_record, version) == 0
        && offsetof(struct pm_process_snapshot_record, size) == 4
        && offsetof(struct pm_process_snapshot_record, state) == 8
        && offsetof(struct pm_process_snapshot_record, flags) == 12
        && offsetof(struct pm_process_snapshot_record, pid) == 16
        && offsetof(
            struct pm_process_snapshot_record,
            parent_pid
        ) == 24
        && offsetof(
            struct pm_process_snapshot_record,
            command_length
        ) == 32
        && offsetof(
            struct pm_process_snapshot_record,
            reserved
        ) == 36
        && offsetof(
            struct pm_process_snapshot_record,
            command
        ) == 40,
    "PM process snapshot record offsets changed"
);
_Static_assert(
    offsetof(struct pm_process_handle, slot) == 0
        && offsetof(struct pm_process_handle, reserved) == 2
        && offsetof(struct pm_process_handle, generation) == 4,
    "PM process handle offsets changed"
);
_Static_assert(
    sizeof(struct pm_reservation_result)
        == PM_RESERVATION_SIZE,
    "PM reservation result ABI changed"
);
_Static_assert(
    offsetof(struct pm_reservation_result, version) == 0
        && offsetof(struct pm_reservation_result, size) == 4
        && offsetof(
            struct pm_reservation_result,
            transaction
        ) == 8
        && offsetof(
            struct pm_reservation_result,
            reserved
        ) == 16,
    "PM reservation result offsets changed"
);
_Static_assert(
    sizeof(struct pm_prepared_result) == PM_PREPARED_SIZE,
    "PM prepared result ABI changed"
);
_Static_assert(
    offsetof(struct pm_prepared_result, version) == 0
        && offsetof(struct pm_prepared_result, size) == 4
        && offsetof(
            struct pm_prepared_result,
            prepared_token
        ) == 8
        && offsetof(struct pm_prepared_result, endpoint) == 16
        && offsetof(struct pm_prepared_result, reserved0) == 20
        && offsetof(struct pm_prepared_result, reserved1) == 24,
    "PM prepared result offsets changed"
);
_Static_assert(
    sizeof(struct pm_exit_begin_result)
        == PM_EXIT_BEGIN_SIZE,
    "PM exit-begin result ABI changed"
);
_Static_assert(
    offsetof(struct pm_exit_begin_result, version) == 0
        && offsetof(struct pm_exit_begin_result, size) == 4
        && offsetof(
            struct pm_exit_begin_result,
            exit_token
        ) == 8
        && offsetof(
            struct pm_exit_begin_result,
            reserved
        ) == 16,
    "PM exit-begin result offsets changed"
);

enum {
    PM_SYSTEM_RECORD_VERSION = 1,
    PM_SYSTEM_RECORD_SIZE = 64,
    PM_SYSTEM_COMMAND_CAPACITY = 16,
};

struct pm_system_snapshot_record {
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
    uint8_t command[PM_SYSTEM_COMMAND_CAPACITY];
};

_Static_assert(
    sizeof(struct pm_system_snapshot_record) == PM_SYSTEM_RECORD_SIZE,
    "PM system snapshot record ABI changed"
);
_Static_assert(
    offsetof(struct pm_system_snapshot_record, command) == 48,
    "PM system snapshot record command offset changed"
);

#endif
