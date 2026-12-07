#ifndef _MICROS_POSIX_ASSERT_DECL
#define _MICROS_POSIX_ASSERT_DECL

_Noreturn void __micros_assert_fail(
    const char *expr,
    const char *file,
    int line
);

#endif

#undef assert
#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
#define assert(expr) ((expr) ? (void)0 : __micros_assert_fail(#expr, __FILE__, __LINE__))
#endif
