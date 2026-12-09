#include "lib/posix/posix_internal.h"

#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

extern int main(int argc, char *argv[]);

_Static_assert(EPERM == MICROS_POSIX_EPERM, "errno mismatch");
_Static_assert(ENOENT == MICROS_POSIX_ENOENT, "errno mismatch");
_Static_assert(EINTR == MICROS_POSIX_EINTR, "errno mismatch");
_Static_assert(EBADF == MICROS_POSIX_EBADF, "errno mismatch");
_Static_assert(ENOMEM == MICROS_POSIX_ENOMEM, "errno mismatch");
_Static_assert(EACCES == MICROS_POSIX_EACCES, "errno mismatch");
_Static_assert(EINVAL == MICROS_POSIX_EINVAL, "errno mismatch");
_Static_assert(EPIPE == MICROS_POSIX_EPIPE, "errno mismatch");
_Static_assert(ERANGE == MICROS_POSIX_ERANGE, "errno mismatch");
_Static_assert(ENOTSUP == MICROS_POSIX_ENOTSUP, "errno mismatch");
_Static_assert(ATEXIT_MAX >= 32, "C17 requires ATEXIT_MAX >= 32");
_Static_assert(sizeof(struct micros_application_client) == 4096, "client must be one page");

/* Two dynamically mapped bounce clients: slot 0 for normal execution, slot 1 for signals. */
static struct micros_application_client *crt_clients;
static volatile sig_atomic_t crt_client_busy[2];
char **environ;

static int crt_errno_value;
static volatile sig_atomic_t crt_signal_epoch;
volatile sig_atomic_t *micros_posix_signal_epoch_slot = &crt_signal_epoch;
static void (*crt_atexit_funcs[ATEXIT_MAX])(void);
static size_t crt_atexit_count;
void (*micros_posix_dlfcn_exit_hook)(void);
void (*micros_posix_mman_exit_hook)(void);
void (*micros_posix_time_atfork_child_hook)(void);
void (*micros_posix_mq_atfork_child_hook)(void);
void (*micros_posix_aio_atfork_child_hook)(void);
void (*micros_posix_stdio_atfork_child_hook)(void);
const struct micros_posix_pthread_hooks *micros_posix_pthread_hooks;

struct micros_application_client *micros_posix_acquire_client(int *slot_out)
{
    if (crt_clients == NULL) {
        *slot_out = -1;
        errno = ENOMEM;
        return NULL;
    }
    for (int i = 0; i < 2; ++i) {
        if (crt_client_busy[i] == 0) {
            crt_client_busy[i] = 1;
            __asm__ volatile("" ::: "memory");
            *(volatile uint8_t *)&crt_clients[i].page[0] = 0;
            *slot_out = i;
            return &crt_clients[i];
        }
    }
    *slot_out = -1;
    errno = EBUSY;
    return NULL;
}

void micros_posix_release_client(int slot)
{
    if (slot == 0 || slot == 1) {
        __asm__ volatile("" ::: "memory");
        crt_client_busy[slot] = 0;
    }
}

bool micros_posix_check_path(const char *path)
{
    if (path == NULL) {
        errno = EINVAL;
        return false;
    }
    if (path[0] == '\0') {
        errno = ENOENT;
        return false;
    }
    return true;
}

bool micros_posix_resolve_dirfd(
    int fd,
    const char *path,
    bool *has_dirfd_out,
    uint32_t *dirfd_out
)
{
    if (path != NULL && path[0] == '/') {
        *has_dirfd_out = false;
        *dirfd_out = 0;
        return true;
    }
    if (fd == AT_FDCWD) {
        *has_dirfd_out = false;
        *dirfd_out = 0;
        return true;
    }
    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        errno = EBADF;
        return false;
    }
    *has_dirfd_out = true;
    *dirfd_out = (uint32_t)fd;
    return true;
}

int *__micros_errno_location(void)
{
    if (micros_posix_pthread_hooks != NULL) {
        int *p = micros_posix_pthread_hooks->errno_location();

        if (p != NULL) {
            return p;
        }
    }
    return &crt_errno_value;
}

void micros_posix_testcancel_if_active(void)
{
    if (micros_posix_pthread_hooks != NULL) {
        micros_posix_pthread_hooks->testcancel();
    }
}

int micros_posix_set_errno(int err)
{
    *__micros_errno_location() = err;
    return -1;
}

int micros_posix_fail_pm(
    enum micros_application_client_error err,
    enum micros_pm_result res
)
{
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_client(err));
    }
    return micros_posix_set_errno(micros_posix_errno_from_pm(res));
}

int micros_posix_fail_vfs(
    enum micros_application_client_error err,
    enum micros_vfs_result res
)
{
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_client(err));
    }
    return micros_posix_set_errno(micros_posix_errno_from_vfs(res));
}

int micros_posix_fail_vm(
    enum micros_application_client_error err,
    enum micros_vm_user_result res
)
{
    if (err != MICROS_APPLICATION_CLIENT_OK) {
        return micros_posix_set_errno(micros_posix_errno_from_client(err));
    }
    return micros_posix_set_errno(micros_posix_errno_from_vm(res));
}

int atexit(void (*func)(void))
{
    if (func == NULL || crt_atexit_count >= ATEXIT_MAX) {
        return -1;
    }
    crt_atexit_funcs[crt_atexit_count++] = func;
    return 0;
}

_Noreturn void _exit(int status)
{
    micros_application_exit((int32_t)status);
}

_Noreturn void _Exit(int status)
{
    micros_application_exit((int32_t)status);
}

_Noreturn void exit(int status)
{
    while (crt_atexit_count > 0) {
        void (*fn)(void) = crt_atexit_funcs[--crt_atexit_count];

        if (fn != NULL) {
            fn();
        }
    }
    if (micros_posix_dlfcn_exit_hook != NULL) {
        micros_posix_dlfcn_exit_hook();
    }
    if (micros_posix_mman_exit_hook != NULL) {
        micros_posix_mman_exit_hook();
    }
    micros_posix_stdio_flush_all();
    _exit(status);
}

_Noreturn void abort(void)
{
    struct sigaction dfl;
    sigset_t set;

    (void)raise(SIGABRT);
    dfl.sa_handler = SIG_DFL;
    dfl.sa_sigaction = NULL;
    dfl.sa_mask = 0;
    dfl.sa_flags = 0;
    (void)sigaction(SIGABRT, &dfl, NULL);
    (void)sigemptyset(&set);
    (void)sigaddset(&set, SIGABRT);
    (void)sigprocmask(SIG_UNBLOCK, &set, NULL);
    (void)raise(SIGABRT);
    _exit(128 + SIGABRT);
}

_Noreturn void __micros_assert_fail(const char *expr, const char *file, int line)
{
    (void)fprintf(stderr, "Assertion failed: %s (%s:%d)\n", expr, file, line);
    abort();
}

extern _Noreturn void micros_posix_pivot_stack(
    int argc,
    char **argv,
    uintptr_t new_sp,
    void (*entry)(int, char **)
);
extern int micros_posix_call_on_stack(
    uintptr_t new_sp,
    int (*fn)(void *),
    void *arg
);

static uintptr_t crt_static_fork_sp;

static int crt_fork_trampoline(void *arg)
{
    struct micros_application_pm_result local_res = {0};
    enum micros_application_client_error err = micros_application_fork(&local_res);

    *(struct micros_application_pm_result *)arg = local_res;
    return (int)err;
}

enum micros_application_client_error micros_posix_fork_call(
    struct micros_application_pm_result *out
)
{
    uintptr_t cur_sp = 0;

    __asm__ volatile("mv %0, sp" : "=r"(cur_sp));
    if (
        crt_static_fork_sp != 0
        && (cur_sp < (uintptr_t)MICROS_APPLICATION_STACK_BASE
            || cur_sp > (uintptr_t)MICROS_APPLICATION_STACK_TOP)
    ) {
        return (enum micros_application_client_error)micros_posix_call_on_stack(
            crt_static_fork_sp, crt_fork_trampoline, out
        );
    }
    return micros_application_fork(out);
}

static _Noreturn void crt_enter_main(int argc, char *argv[])
{
    int status = main(argc, argv);

    exit(status);
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    struct micros_application_vm_result vm_res = {0};
    struct micros_application_vm_result stack_res = {0};
    enum {
        CRT_MAIN_STACK_PAGES = 8,
        CRT_MAIN_STACK_TOTAL = (CRT_MAIN_STACK_PAGES + 1) * 4096,
    };
    uintptr_t cur_sp = 0;
    uintptr_t stack_top;

    crt_errno_value = 0;
    crt_static_fork_sp = 0;
    crt_client_busy[0] = 0;
    crt_client_busy[1] = 0;
    if (
        micros_application_mmap(
            0, 2U * sizeof(*crt_clients),
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS,
            &vm_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
    ) {
        _exit(127);
    }
    crt_clients = (struct micros_application_client *)(uintptr_t)vm_res.address;
    *(volatile uint8_t *)&crt_clients[0].page[0] = 0;
    *(volatile uint8_t *)&crt_clients[1].page[0] = 0;
    micros_posix_heap_init();
    micros_posix_env_init(envp);
    micros_posix_stdio_init();

    /* Pivot main() onto a 32 KiB demand-paged dynamic stack with a 4 KiB PROT_NONE guard page,
     * preserving the idle lower portion of the static stack page as the private fork() trampoline. */
    __asm__ volatile("mv %0, sp" : "=r"(cur_sp));
    if (
        cur_sp >= (uintptr_t)MICROS_APPLICATION_STACK_BASE + 512U
        && cur_sp <= (uintptr_t)MICROS_APPLICATION_STACK_TOP
        && micros_application_mmap(
            0, CRT_MAIN_STACK_TOTAL,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS,
            &stack_res
        ) == MICROS_APPLICATION_CLIENT_OK
        && stack_res.result == MICROS_VM_USER_RESULT_OK
    ) {
        struct micros_application_vm_result prot_res = {0};

        if (
            micros_application_mprotect(stack_res.address, 4096, 0, &prot_res)
                == MICROS_APPLICATION_CLIENT_OK
            && prot_res.result == MICROS_VM_USER_RESULT_OK
        ) {
            crt_static_fork_sp = (cur_sp - 64U) & ~(uintptr_t)15U;
            stack_top = (uintptr_t)(stack_res.address + CRT_MAIN_STACK_TOTAL) & ~(uintptr_t)15U;
            *(volatile uint8_t *)(stack_top - 16U) = 0;
            micros_posix_pivot_stack(argc, argv, stack_top, crt_enter_main);
        } else {
            struct micros_application_vm_result unmap_res = {0};

            (void)micros_application_munmap(stack_res.address, CRT_MAIN_STACK_TOTAL, &unmap_res);
        }
    }
    crt_enter_main(argc, argv);
}
