#ifndef _MICROS_POSIX_ASSERT_H
#define _MICROS_POSIX_ASSERT_H

_Noreturn void __micros_assert_fail(
    const char *expr,
    const char *file,
    int line
);

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
#define assert(expr) ((expr) ? (void)0 : __micros_assert_fail(#expr, __FILE__, __LINE__))
#endif

#endif
