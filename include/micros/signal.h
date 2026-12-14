#ifndef MICROS_SIGNAL_H
#define MICROS_SIGNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/user_context.h"

enum {
    MICROS_SIGHUP = 1,
    MICROS_SIGINT = 2,
    MICROS_SIGQUIT = 3,
    MICROS_SIGILL = 4,
    MICROS_SIGTRAP = 5,
    MICROS_SIGABRT = 6,
    MICROS_SIGBUS = 7,
    MICROS_SIGFPE = 8,
    MICROS_SIGKILL = 9,
    MICROS_SIGUSR1 = 10,
    MICROS_SIGSEGV = 11,
    MICROS_SIGUSR2 = 12,
    MICROS_SIGPIPE = 13,
    MICROS_SIGALRM = 14,
    MICROS_SIGTERM = 15,
    MICROS_SIGCHLD = 17,
    MICROS_SIGCONT = 18,
    MICROS_SIGSTOP = 19,
    MICROS_SIGTSTP = 20,
    MICROS_SIGTTIN = 21,
    MICROS_SIGTTOU = 22,
    MICROS_SIGURG = 23,
    MICROS_SIGXCPU = 24,
    MICROS_SIGXFSZ = 25,
    MICROS_SIGVTALRM = 26,
    MICROS_SIGPROF = 27,
    MICROS_SIGWINCH = 28,
    MICROS_SIGSYS = 31,
    MICROS_SIGRTMIN = 32,
    MICROS_SIGRTMAX = 63,
    MICROS_SIGNAL_MIN = 1,
    MICROS_SIGNAL_MAX = 63,
};

#define MICROS_SIGNAL_BIT(signo) (UINT64_C(1) << ((uint32_t)(signo) - 1U))
#define MICROS_SIGNAL_ALL_MASK UINT64_C(0x7fffffffffffffff)
#define MICROS_SIGNAL_UNCATCHABLE_MASK \
    (MICROS_SIGNAL_BIT(MICROS_SIGKILL) | MICROS_SIGNAL_BIT(MICROS_SIGSTOP))
#define MICROS_SIGNAL_STOP_MASK \
    (MICROS_SIGNAL_BIT(MICROS_SIGSTOP) | MICROS_SIGNAL_BIT(MICROS_SIGTSTP) \
     | MICROS_SIGNAL_BIT(MICROS_SIGTTIN) | MICROS_SIGNAL_BIT(MICROS_SIGTTOU))

enum micros_signal_default_action {
    MICROS_SIGNAL_DEFAULT_TERMINATE = 0,
    MICROS_SIGNAL_DEFAULT_IGNORE = 1,
    MICROS_SIGNAL_DEFAULT_STOP = 2,
    MICROS_SIGNAL_DEFAULT_CONTINUE = 3,
};

enum micros_sigaction_disposition {
    MICROS_SIG_DFL = 0,
    MICROS_SIG_IGN = 1,
    MICROS_SIG_CATCH = 2,
};

#define MICROS_SA_NODEFER UINT32_C(0x00000001)
#define MICROS_SA_RESETHAND UINT32_C(0x00000002)
#define MICROS_SA_NOCLDSTOP UINT32_C(0x00000004)
#define MICROS_SA_DEFINED_MASK \
    (MICROS_SA_NODEFER | MICROS_SA_RESETHAND | MICROS_SA_NOCLDSTOP)

enum micros_sigmask_how {
    MICROS_SIG_QUERY = 0,
    MICROS_SIG_BLOCK = 1,
    MICROS_SIG_UNBLOCK = 2,
    MICROS_SIG_SETMASK = 3,
};

#define MICROS_SIGNAL_FRAME_MAGIC UINT64_C(0x5349474652414d45)
#define MICROS_SIGNAL_FRAME_VERSION UINT32_C(1)
#define MICROS_FAULT_CAUSE_SIGNAL_STACK UINT32_C(0x1000000f)
#define MICROS_FAULT_CAUSE_SYSCALL_ENTRY UINT32_C(0x10000010)
#define MICROS_FAULT_CAUSE_SYSCALL_EXIT UINT32_C(0x10000011)
#define MICROS_FAULT_CAUSE_OOM UINT32_C(0x10000012)

enum {
    MICROS_SI_USER = 0,
    MICROS_SI_QUEUE = -1,
    MICROS_SI_TIMER = -2,
    MICROS_SI_ASYNCIO = -3,
    MICROS_SI_MESGQ = -4,
};

#define micros_si_code_is_valid(code) \
    ((int32_t)(code) >= MICROS_SI_MESGQ && (int32_t)(code) <= MICROS_SI_USER)

struct micros_pm_signal_delivery {
    uint32_t signo;
    uint32_t flags;
    uint64_t handler_pc;
    uint64_t restorer_pc;
    uint64_t saved_mask;
    int32_t si_code;
    uint32_t si_pid;
    uint32_t si_uid;
    uint32_t reserved;
    uint64_t si_value;
};

struct micros_pm_signal_return_result {
    uint32_t version;
    uint32_t size;
    uint64_t saved_mask;
    uint64_t reserved[2];
};

struct micros_signal_frame {
    uint64_t magic;
    uint32_t version;
    uint32_t signo;
    uint64_t saved_mask;
    uint64_t flags;
    struct micros_user_context saved_context;
    int32_t si_code;
    uint32_t si_pid;
    uint32_t si_uid;
    uint32_t reserved;
    uint64_t si_value;
};

_Static_assert(
    sizeof(struct micros_pm_signal_delivery) == 56,
    "PM signal delivery descriptor size changed"
);
_Static_assert(
    sizeof(struct micros_pm_signal_return_result) == 32,
    "PM signal return result ABI changed"
);
_Static_assert(
    offsetof(struct micros_pm_signal_return_result, version) == 0
        && offsetof(struct micros_pm_signal_return_result, size) == 4
        && offsetof(struct micros_pm_signal_return_result, saved_mask) == 8
        && offsetof(struct micros_pm_signal_return_result, reserved) == 16,
    "PM signal return result offsets changed"
);
_Static_assert(
    sizeof(struct micros_signal_frame) == 320
        && sizeof(struct micros_signal_frame) % 16 == 0,
    "signal frame ABI must be 320 bytes and 16-byte aligned"
);
_Static_assert(
    offsetof(struct micros_signal_frame, magic) == 0
        && offsetof(struct micros_signal_frame, version) == 8
        && offsetof(struct micros_signal_frame, signo) == 12
        && offsetof(struct micros_signal_frame, saved_mask) == 16
        && offsetof(struct micros_signal_frame, flags) == 24
        && offsetof(struct micros_signal_frame, saved_context) == 32
        && offsetof(struct micros_signal_frame, si_code) == 296
        && offsetof(struct micros_signal_frame, si_pid) == 300
        && offsetof(struct micros_signal_frame, si_uid) == 304
        && offsetof(struct micros_signal_frame, reserved) == 308
        && offsetof(struct micros_signal_frame, si_value) == 312,
    "signal frame offsets changed"
);

#define micros_signal_is_valid(signo) \
    ((uint32_t)(signo) >= MICROS_SIGNAL_MIN && (uint32_t)(signo) <= MICROS_SIGNAL_MAX)

#define micros_signal_is_uncatchable(signo) \
    ((uint32_t)(signo) == MICROS_SIGKILL || (uint32_t)(signo) == MICROS_SIGSTOP)

#define micros_signal_default_action(signo) \
    (((uint32_t)(signo) == MICROS_SIGCHLD || (uint32_t)(signo) == MICROS_SIGURG \
      || (uint32_t)(signo) == MICROS_SIGWINCH) \
         ? MICROS_SIGNAL_DEFAULT_IGNORE \
         : (((uint32_t)(signo) == MICROS_SIGSTOP || (uint32_t)(signo) == MICROS_SIGTSTP \
             || (uint32_t)(signo) == MICROS_SIGTTIN || (uint32_t)(signo) == MICROS_SIGTTOU) \
                ? MICROS_SIGNAL_DEFAULT_STOP \
                : ((uint32_t)(signo) == MICROS_SIGCONT \
                       ? MICROS_SIGNAL_DEFAULT_CONTINUE \
                       : MICROS_SIGNAL_DEFAULT_TERMINATE)))

#define micros_signal_default_generates_core(signo) \
    ((uint32_t)(signo) == MICROS_SIGQUIT || (uint32_t)(signo) == MICROS_SIGILL \
     || (uint32_t)(signo) == MICROS_SIGTRAP || (uint32_t)(signo) == MICROS_SIGABRT \
     || (uint32_t)(signo) == MICROS_SIGBUS || (uint32_t)(signo) == MICROS_SIGFPE \
     || (uint32_t)(signo) == MICROS_SIGSEGV || (uint32_t)(signo) == MICROS_SIGXCPU \
     || (uint32_t)(signo) == MICROS_SIGXFSZ || (uint32_t)(signo) == MICROS_SIGSYS)

#endif
