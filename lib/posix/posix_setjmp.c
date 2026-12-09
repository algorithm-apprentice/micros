#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>

_Static_assert(sizeof(__micros_jmp_buf_storage) == 128U, "jmp_buf storage size mismatch");
_Static_assert(offsetof(__micros_jmp_buf_storage, __regs) == 0U, "jmp_buf regs offset mismatch");
_Static_assert(
    offsetof(__micros_jmp_buf_storage, __saved_mask) == 112U,
    "jmp_buf saved_mask offset mismatch"
);
_Static_assert(
    offsetof(__micros_jmp_buf_storage, __has_mask) == 120U,
    "jmp_buf has_mask offset mismatch"
);

int __micros_sigsetjmp_tail(__micros_jmp_buf_storage *env);

int __micros_sigsetjmp_tail(__micros_jmp_buf_storage *env)
{
    int saved_errno = errno;
    sigset_t mask = 0;

    env->__saved_mask = 0;
    env->__has_mask = 0;
    if (sigprocmask(SIG_SETMASK, NULL, &mask) == 0) {
        env->__saved_mask = (uint64_t)mask;
        env->__has_mask = 1U;
    }
    errno = saved_errno;
    return 0;
}

_Noreturn void siglongjmp(sigjmp_buf env, int val)
{
    if (env[0].__has_mask != 0U) {
        int saved_errno = errno;
        sigset_t mask = (sigset_t)env[0].__saved_mask;

        (void)sigprocmask(SIG_SETMASK, &mask, NULL);
        errno = saved_errno;
    }
    longjmp(env, val);
}
