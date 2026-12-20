#ifndef SIGNAL_H
#define SIGNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/user_context.h"

enum {
    KSIGHUP = 1,
    KSIGINT = 2,
    KSIGQUIT = 3,
    KSIGILL = 4,
    KSIGTRAP = 5,
    KSIGABRT = 6,
    KSIGBUS = 7,
    KSIGFPE = 8,
    KSIGKILL = 9,
    KSIGUSR1 = 10,
    KSIGSEGV = 11,
    KSIGUSR2 = 12,
    KSIGPIPE = 13,
    KSIGALRM = 14,
    KSIGTERM = 15,
    KSIGCHLD = 17,
    KSIGCONT = 18,
    KSIGSTOP = 19,
    KSIGTSTP = 20,
    KSIGTTIN = 21,
    KSIGTTOU = 22,
    KSIGURG = 23,
    KSIGXCPU = 24,
    KSIGXFSZ = 25,
    KSIGVTALRM = 26,
    KSIGPROF = 27,
    KSIGWINCH = 28,
    KSIGINFO = 29,
    KSIGSYS = 31,
    KSIGRTMIN = 32,
    KSIGRTMAX = 63,
    SIGNAL_MIN = 1,
    SIGNAL_MAX = 63,
};

#define SIGNAL_BIT(signo) (UINT64_C(1) << ((uint32_t)(signo) - 1U))
#define SIGNAL_ALL_MASK UINT64_C(0x7fffffffffffffff)
#define SIGNAL_UNCATCHABLE_MASK \
    (SIGNAL_BIT(KSIGKILL) | SIGNAL_BIT(KSIGSTOP))
#define SIGNAL_STOP_MASK \
    (SIGNAL_BIT(KSIGSTOP) | SIGNAL_BIT(KSIGTSTP) \
     | SIGNAL_BIT(KSIGTTIN) | SIGNAL_BIT(KSIGTTOU))

enum signal_default_action {
    SIGNAL_DEFAULT_TERMINATE = 0,
    SIGNAL_DEFAULT_IGNORE = 1,
    SIGNAL_DEFAULT_STOP = 2,
    SIGNAL_DEFAULT_CONTINUE = 3,
};

enum ksig_disposition {
    KSIG_DFL = 0,
    KSIG_IGN = 1,
    KSIG_CATCH = 2,
};

#define KSA_NODEFER UINT32_C(0x00000001)
#define KSA_RESETHAND UINT32_C(0x00000002)
#define KSA_NOCLDSTOP UINT32_C(0x00000004)
#define KSA_DEFINED_MASK \
    (KSA_NODEFER | KSA_RESETHAND | KSA_NOCLDSTOP)

enum ksig_mask_how {
    KSIG_QUERY = 0,
    KSIG_BLOCK = 1,
    KSIG_UNBLOCK = 2,
    KSIG_SETMASK = 3,
};

#define SIGNAL_FRAME_MAGIC UINT64_C(0x5349474652414d45)
#define SIGNAL_FRAME_VERSION UINT32_C(1)
#define SIG_FAULT_CAUSE_SIGNAL_STACK UINT32_C(0x1000000f)
#define SIG_FAULT_CAUSE_SYSCALL_ENTRY UINT32_C(0x10000010)
#define SIG_FAULT_CAUSE_SYSCALL_EXIT UINT32_C(0x10000011)
#define SIG_FAULT_CAUSE_OOM UINT32_C(0x10000012)

enum {
    KSI_USER = 0,
    KSI_QUEUE = -1,
    KSI_TIMER = -2,
    KSI_ASYNCIO = -3,
    KSI_MESGQ = -4,
};

#define ksig_si_code_is_valid(code) \
    ((int32_t)(code) >= KSI_MESGQ && (int32_t)(code) <= KSI_USER)

struct pm_signal_delivery {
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

struct pm_signal_return_result {
    uint32_t version;
    uint32_t size;
    uint64_t saved_mask;
    uint64_t reserved[2];
};

struct signal_frame {
    uint64_t magic;
    uint32_t version;
    uint32_t signo;
    uint64_t saved_mask;
    uint64_t flags;
    struct user_context saved_context;
    int32_t si_code;
    uint32_t si_pid;
    uint32_t si_uid;
    uint32_t reserved;
    uint64_t si_value;
};

_Static_assert(
    sizeof(struct pm_signal_delivery) == 56,
    "PM signal delivery descriptor size changed"
);
_Static_assert(
    sizeof(struct pm_signal_return_result) == 32,
    "PM signal return result ABI changed"
);
_Static_assert(
    offsetof(struct pm_signal_return_result, version) == 0
        && offsetof(struct pm_signal_return_result, size) == 4
        && offsetof(struct pm_signal_return_result, saved_mask) == 8
        && offsetof(struct pm_signal_return_result, reserved) == 16,
    "PM signal return result offsets changed"
);
_Static_assert(
    sizeof(struct signal_frame) == 320
        && sizeof(struct signal_frame) % 16 == 0,
    "signal frame ABI must be 320 bytes and 16-byte aligned"
);
_Static_assert(
    offsetof(struct signal_frame, magic) == 0
        && offsetof(struct signal_frame, version) == 8
        && offsetof(struct signal_frame, signo) == 12
        && offsetof(struct signal_frame, saved_mask) == 16
        && offsetof(struct signal_frame, flags) == 24
        && offsetof(struct signal_frame, saved_context) == 32
        && offsetof(struct signal_frame, si_code) == 296
        && offsetof(struct signal_frame, si_pid) == 300
        && offsetof(struct signal_frame, si_uid) == 304
        && offsetof(struct signal_frame, reserved) == 308
        && offsetof(struct signal_frame, si_value) == 312,
    "signal frame offsets changed"
);

#define signal_is_valid(signo) \
    ((uint32_t)(signo) >= SIGNAL_MIN && (uint32_t)(signo) <= SIGNAL_MAX)

#define signal_is_uncatchable(signo) \
    ((uint32_t)(signo) == KSIGKILL || (uint32_t)(signo) == KSIGSTOP)

#define signal_default_action(signo) \
    (((uint32_t)(signo) == KSIGCHLD || (uint32_t)(signo) == KSIGURG \
      || (uint32_t)(signo) == KSIGWINCH || (uint32_t)(signo) == KSIGINFO) \
         ? SIGNAL_DEFAULT_IGNORE \
         : (((uint32_t)(signo) == KSIGSTOP || (uint32_t)(signo) == KSIGTSTP \
             || (uint32_t)(signo) == KSIGTTIN || (uint32_t)(signo) == KSIGTTOU) \
                ? SIGNAL_DEFAULT_STOP \
                : ((uint32_t)(signo) == KSIGCONT \
                       ? SIGNAL_DEFAULT_CONTINUE \
                       : SIGNAL_DEFAULT_TERMINATE)))

#define signal_default_generates_core(signo) \
    ((uint32_t)(signo) == KSIGQUIT || (uint32_t)(signo) == KSIGILL \
     || (uint32_t)(signo) == KSIGTRAP || (uint32_t)(signo) == KSIGABRT \
     || (uint32_t)(signo) == KSIGBUS || (uint32_t)(signo) == KSIGFPE \
     || (uint32_t)(signo) == KSIGSEGV || (uint32_t)(signo) == KSIGXCPU \
     || (uint32_t)(signo) == KSIGXFSZ || (uint32_t)(signo) == KSIGSYS)

#endif
