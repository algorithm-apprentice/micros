#ifndef PLIBC_LIB_POSIX_INTERNAL_H
#define PLIBC_LIB_POSIX_INTERNAL_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <time.h>

#include "lib/posix/posix_core.h"
#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/runtime.h"

struct __micros_pthread_cleanup_node;

struct plibc_pthread_hooks {
    int *(*errno_location)(void);
    volatile sig_atomic_t *(*signal_epoch_location)(void);
    struct app_client *(*acquire_thread_client)(void);
    void (*release_thread_client)(void);
    void (*testcancel)(void);
    int (*wait_step_hook)(
        clockid_t clock_id,
        bool has_timeout,
        const struct timespec *abstime
    );
    int (*sleep_hook)(
        clockid_t clockid,
        int flags,
        const struct timespec *rqtp,
        struct timespec *rmtp
    );
    int (*io_wait_hook)(int fd, bool for_write);
    void (*atfork_prepare)(void);
    void (*atfork_lock_internal)(void);
    void (*atfork_unlock_internal)(void);
    void (*atfork_parent)(void);
    void (*atfork_child)(bool run_handlers);
    int (*sigmask_hook)(int how, const sigset_t *set, sigset_t *oldset, bool deliver);
    bool (*sig_accept_or_forward)(int signo, const struct signal_frame *frame);
    void (*deliver_pending_signals)(void);
    sigset_t (*sigpending_hook)(void);
    int (*sigwait_hook)(
        sigset_t wait_set,
        bool has_timeout,
        const struct timespec *timeout,
        siginfo_t *info_out
    );
    bool (*cancel_pending)(void);
    uint64_t (*thread_key_hook)(void);
    void (*cleanup_push)(
        struct __micros_pthread_cleanup_node *node,
        void (*routine)(void *),
        void *arg
    );
    void (*cleanup_pop)(struct __micros_pthread_cleanup_node *node, int execute);
    int (*thread_cputime_hook)(clockid_t clockid, bool query_time, uint64_t *ns_out);
};

extern struct plibc_allocator plibc_heap;
volatile sig_atomic_t *plibc_signal_epoch_location(void);
#define plibc_signal_epoch (*plibc_signal_epoch_location())
static inline bool plibc_should_restart_eintr(sig_atomic_t before_epoch)
{
    sig_atomic_t now = plibc_signal_epoch;

    return now != before_epoch
        && (((uint32_t)now >> 16) == ((uint32_t)before_epoch >> 16));
}
void plibc_heap_lock(void);
void plibc_heap_unlock(void);
void plibc_crt_atfork_prepare(void);
void plibc_crt_atfork_parent(void);
void plibc_crt_atfork_child(void);
void plibc_libc_atfork_prepare(void);
void plibc_libc_atfork_parent(void);
void plibc_libc_atfork_child(void);
extern void (*plibc_dlfcn_exit_hook)(void);
extern void (*plibc_mman_exit_hook)(void);
extern void (*plibc_mman_atfork_child_hook)(void);
extern void (*plibc_sysv_exit_hook)(void);
extern void (*plibc_sysv_atfork_prepare_hook)(void);
extern void (*plibc_sysv_atfork_parent_hook)(void);
extern void (*plibc_sysv_atfork_child_hook)(void);
extern void (*plibc_sysv_pre_exec_hook)(void);
extern void (*plibc_sysv_exec_failed_hook)(void);
extern void (*plibc_syslog_atfork_prepare_hook)(void);
extern void (*plibc_syslog_atfork_parent_hook)(void);
extern void (*plibc_syslog_atfork_child_hook)(void);
extern void (*plibc_time_atfork_child_hook)(void);
extern void (*plibc_mq_atfork_child_hook)(void);
extern void (*plibc_aio_atfork_child_hook)(void);
extern void (*plibc_stdio_atfork_child_hook)(void);
extern const struct plibc_pthread_hooks *plibc_pthread_hooks;

struct plibc_fenv_state;
struct plibc_fenv_state *plibc_fenv_current(void);

void plibc_testcancel_if_active(void);
bool plibc_signal_dispatch_user(int signum, const siginfo_t *fwd_info);
int plibc_raw_clock_nanosleep(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
);

struct app_client *plibc_acquire_client(int *slot_out);
void plibc_release_client(int slot);
bool plibc_check_path(const char *path);
bool plibc_resolve_dirfd(
    int fd,
    const char *path,
    bool *has_dirfd_out,
    uint32_t *dirfd_out
);

void plibc_stdio_init(void);
void plibc_stdio_flush_all(void);
void plibc_heap_init(void);
void plibc_env_init(char **envp);
enum app_client_error plibc_fork_call(
    struct app_pm_result *out
);

static inline micros_runtime_result_t plibc_futex_wake_retry(
    const uint32_t *uaddr,
    uint32_t max_wake,
    uint32_t flags,
    uint32_t *woken_out
)
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        micros_runtime_result_t res = micros_runtime_futex_wake(
            uaddr, max_wake, flags, woken_out
        );

        if (res != SYSCALL_ABI_MEMORY_FAULT) {
            return res;
        }
        if (uaddr != NULL) {
            (void)*(const volatile uint32_t *)uaddr;
        }
        if (woken_out != NULL) {
            *(volatile uint32_t *)woken_out = *(volatile uint32_t *)woken_out;
        }
    }
    return SYSCALL_ABI_MEMORY_FAULT;
}

int plibc_set_errno(int err);
int plibc_fail_pm(
    enum app_client_error err,
    enum pm_result res
);
int plibc_fail_vfs(
    enum app_client_error err,
    enum vfs_result res
);
int plibc_fail_vm(
    enum app_client_error err,
    enum vm_user_result res
);

int plibc_timed_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime,
    sig_atomic_t signal_epoch
);
int plibc_fail_wait(int werr);
void plibc_sleep_1ms(void);

int plibc_encode_wait_status(
    enum pm_exit_kind kind,
    int32_t code
);

ssize_t plibc_write_chunk(
    int fd,
    const void *buf,
    size_t count,
    bool raise_signals
);

struct rusage;
void plibc_fill_rusage(
    const struct pm_rusage_snapshot *snap,
    struct rusage *out
);

struct __micros_file;
struct __micros_locale;
uint8_t plibc_locale_mask(void);
uint8_t plibc_locale_obj_mask(struct __micros_locale *loc);
static inline bool plibc_locale_category_is_utf8(int category)
{
    return ((plibc_locale_mask() >> (unsigned int)(category - 1)) & 1U) != 0U;
}
static inline bool plibc_locale_obj_category_is_utf8(struct __micros_locale *loc, int category)
{
    return ((plibc_locale_obj_mask(loc) >> (unsigned int)(category - 1)) & 1U) != 0U;
}
static inline bool plibc_locale_is_utf8(void)
{
    return (plibc_locale_mask() & 2U) != 0U;
}
static inline bool plibc_locale_obj_is_utf8(struct __micros_locale *loc)
{
    return (plibc_locale_obj_mask(loc) & 2U) != 0U;
}
void plibc_stdio_lock_enter(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node
);
void plibc_stdio_lock_leave(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node,
    bool unlock
);
bool plibc_stdio_wide_state(
    struct __micros_file *stream,
    int8_t **orient_out,
    uint32_t **unget_wc_out,
    uint32_t **flags_out,
    uint32_t *unget_wc_flag_out,
    uint32_t *err_flag_out,
    uint32_t *eof_flag_out,
    uint32_t *write_flag_out
);

enum {
    PLIBC_STDIO_OPEN_READ = 0x02U,
    PLIBC_STDIO_OPEN_WRITE = 0x04U,
    PLIBC_STDIO_OPEN_APPEND = 0x80U,
};

struct plibc_stdio_backend {
    ssize_t (*read)(void *ctx, uint8_t *dst, size_t len);
    ssize_t (*write)(void *ctx, const uint8_t *src, size_t len);
    off_t (*seek)(void *ctx, off_t offset, int whence);
    int (*flush)(void *ctx);
    int (*close)(void *ctx);
    int (*putwc)(void *ctx, int32_t wc);
};

struct __micros_file *plibc_stdio_open_backend(
    uint32_t open_flags,
    int8_t initial_orient,
    const struct plibc_stdio_backend *backend,
    void *backend_ctx
);
int plibc_stdio_backend_putwc_unlocked(struct __micros_file *stream, int32_t wc);
bool plibc_stdio_is_readable_unlocked(struct __micros_file *stream);
void plibc_stdio_set_err_unlocked(struct __micros_file *stream);
void plibc_stdio_set_byte_orient_unlocked(struct __micros_file *stream);
int plibc_stdio_ungetc_unlocked(int c, struct __micros_file *stream);
uint32_t plibc_fgetwc_unlocked(struct __micros_file *stream);
uint32_t plibc_fputwc_unlocked(int32_t wc, struct __micros_file *stream);
uint32_t plibc_ungetwc_unlocked(uint32_t wc, struct __micros_file *stream);

#endif
