#ifndef MICROS_LIB_POSIX_INTERNAL_H
#define MICROS_LIB_POSIX_INTERNAL_H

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

struct micros_posix_pthread_hooks {
    int *(*errno_location)(void);
    volatile sig_atomic_t *(*signal_epoch_location)(void);
    struct micros_application_client *(*acquire_thread_client)(void);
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
    bool (*sig_accept_or_forward)(int signo, const struct micros_signal_frame *frame);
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

extern struct micros_posix_allocator micros_posix_heap;
volatile sig_atomic_t *micros_posix_signal_epoch_location(void);
#define micros_posix_signal_epoch (*micros_posix_signal_epoch_location())
void micros_posix_heap_lock(void);
void micros_posix_heap_unlock(void);
void micros_posix_crt_atfork_prepare(void);
void micros_posix_crt_atfork_parent(void);
void micros_posix_crt_atfork_child(void);
void micros_posix_libc_atfork_prepare(void);
void micros_posix_libc_atfork_parent(void);
void micros_posix_libc_atfork_child(void);
extern void (*micros_posix_dlfcn_exit_hook)(void);
extern void (*micros_posix_mman_exit_hook)(void);
extern void (*micros_posix_mman_atfork_child_hook)(void);
extern void (*micros_posix_sysv_exit_hook)(void);
extern void (*micros_posix_sysv_atfork_prepare_hook)(void);
extern void (*micros_posix_sysv_atfork_parent_hook)(void);
extern void (*micros_posix_sysv_atfork_child_hook)(void);
extern void (*micros_posix_sysv_pre_exec_hook)(void);
extern void (*micros_posix_sysv_exec_failed_hook)(void);
extern void (*micros_posix_syslog_atfork_prepare_hook)(void);
extern void (*micros_posix_syslog_atfork_parent_hook)(void);
extern void (*micros_posix_syslog_atfork_child_hook)(void);
extern void (*micros_posix_time_atfork_child_hook)(void);
extern void (*micros_posix_mq_atfork_child_hook)(void);
extern void (*micros_posix_aio_atfork_child_hook)(void);
extern void (*micros_posix_stdio_atfork_child_hook)(void);
extern const struct micros_posix_pthread_hooks *micros_posix_pthread_hooks;

struct micros_fenv_state;
struct micros_fenv_state *micros_posix_fenv_current(void);

void micros_posix_testcancel_if_active(void);
bool micros_posix_signal_dispatch_user(int signum, const siginfo_t *fwd_info);
int micros_posix_raw_clock_nanosleep(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
);

struct micros_application_client *micros_posix_acquire_client(int *slot_out);
void micros_posix_release_client(int slot);
bool micros_posix_check_path(const char *path);
bool micros_posix_resolve_dirfd(
    int fd,
    const char *path,
    bool *has_dirfd_out,
    uint32_t *dirfd_out
);

void micros_posix_stdio_init(void);
void micros_posix_stdio_flush_all(void);
void micros_posix_heap_init(void);
void micros_posix_env_init(char **envp);
enum micros_application_client_error micros_posix_fork_call(
    struct micros_application_pm_result *out
);

static inline micros_runtime_result_t micros_posix_futex_wake_retry(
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

        if (res != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
            return res;
        }
        if (uaddr != NULL) {
            (void)*(const volatile uint32_t *)uaddr;
        }
        if (woken_out != NULL) {
            *(volatile uint32_t *)woken_out = *(volatile uint32_t *)woken_out;
        }
    }
    return MICROS_SYSCALL_ABI_MEMORY_FAULT;
}

int micros_posix_set_errno(int err);
int micros_posix_fail_pm(
    enum micros_application_client_error err,
    enum micros_pm_result res
);
int micros_posix_fail_vfs(
    enum micros_application_client_error err,
    enum micros_vfs_result res
);
int micros_posix_fail_vm(
    enum micros_application_client_error err,
    enum micros_vm_user_result res
);

int micros_posix_timed_wait_step(
    clockid_t clock_id,
    bool has_timeout,
    const struct timespec *abstime,
    sig_atomic_t signal_epoch
);
int micros_posix_fail_wait(int werr);
void micros_posix_sleep_1ms(void);

int micros_posix_encode_wait_status(
    enum micros_pm_exit_kind kind,
    int32_t code
);

ssize_t micros_posix_write_chunk(
    int fd,
    const void *buf,
    size_t count,
    bool raise_sigxfsz
);

struct rusage;
void micros_posix_fill_rusage(
    const struct micros_pm_rusage_snapshot *snap,
    struct rusage *out
);

struct __micros_file;
struct __micros_locale;
uint8_t micros_posix_locale_mask(void);
uint8_t micros_posix_locale_obj_mask(struct __micros_locale *loc);
static inline bool micros_posix_locale_category_is_utf8(int category)
{
    return ((micros_posix_locale_mask() >> (unsigned int)(category - 1)) & 1U) != 0U;
}
static inline bool micros_posix_locale_obj_category_is_utf8(struct __micros_locale *loc, int category)
{
    return ((micros_posix_locale_obj_mask(loc) >> (unsigned int)(category - 1)) & 1U) != 0U;
}
static inline bool micros_posix_locale_is_utf8(void)
{
    return (micros_posix_locale_mask() & 2U) != 0U;
}
static inline bool micros_posix_locale_obj_is_utf8(struct __micros_locale *loc)
{
    return (micros_posix_locale_obj_mask(loc) & 2U) != 0U;
}
void micros_posix_stdio_lock_enter(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node
);
void micros_posix_stdio_lock_leave(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node,
    bool unlock
);
bool micros_posix_stdio_wide_state(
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
    MICROS_STDIO_OPEN_READ = 0x02U,
    MICROS_STDIO_OPEN_WRITE = 0x04U,
    MICROS_STDIO_OPEN_APPEND = 0x80U,
};

struct micros_stdio_backend {
    ssize_t (*read)(void *ctx, uint8_t *dst, size_t len);
    ssize_t (*write)(void *ctx, const uint8_t *src, size_t len);
    off_t (*seek)(void *ctx, off_t offset, int whence);
    int (*flush)(void *ctx);
    int (*close)(void *ctx);
    int (*putwc)(void *ctx, int32_t wc);
};

struct __micros_file *micros_posix_stdio_open_backend(
    uint32_t open_flags,
    int8_t initial_orient,
    const struct micros_stdio_backend *backend,
    void *backend_ctx
);
int micros_posix_stdio_backend_putwc_unlocked(struct __micros_file *stream, int32_t wc);
bool micros_posix_stdio_is_readable_unlocked(struct __micros_file *stream);
void micros_posix_stdio_set_err_unlocked(struct __micros_file *stream);
void micros_posix_stdio_set_byte_orient_unlocked(struct __micros_file *stream);
int micros_posix_stdio_ungetc_unlocked(int c, struct __micros_file *stream);
uint32_t micros_posix_fgetwc_unlocked(struct __micros_file *stream);
uint32_t micros_posix_fputwc_unlocked(int32_t wc, struct __micros_file *stream);
uint32_t micros_posix_ungetwc_unlocked(uint32_t wc, struct __micros_file *stream);

#endif
