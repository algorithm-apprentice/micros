#include "lib/posix/posix_internal.h"

#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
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

struct micros_application_client micros_posix_client;
char micros_posix_cwd[256] = "/";
char **environ;

static int crt_errno_value;
static void (*crt_atexit_funcs[16])(void);
static size_t crt_atexit_count;

int *__micros_errno_location(void)
{
    return &crt_errno_value;
}

int micros_posix_set_errno(int err)
{
    crt_errno_value = err;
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
    if (func == NULL || crt_atexit_count >= 16U) {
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

int micros_application_main(int argc, char *argv[], char *envp[])
{
    int status;

    crt_errno_value = 0;
    micros_posix_heap_init();
    micros_posix_env_init(envp);
    micros_posix_stdio_init();
    status = main(argc, argv);
    exit(status);
}
