#ifndef _MICROS_BSD_SYS_CDEFS_H
#define _MICROS_BSD_SYS_CDEFS_H

#ifdef __cplusplus
#define __BEGIN_DECLS extern "C" {
#define __END_DECLS }
#else
#define __BEGIN_DECLS
#define __END_DECLS
#endif

#define __P(protos) protos
#define __CONCAT1(x, y) x ## y
#define __CONCAT(x, y) __CONCAT1(x, y)
#define __STRING(x) #x

#if defined(__GNUC__) || defined(__clang__)
#define __dead __attribute__((__noreturn__))
#define __pure __attribute__((__pure__))
#define __constfunc __attribute__((__const__))
#define __unused __attribute__((__unused__))
#define __used __attribute__((__used__))
#define __packed __attribute__((__packed__))
#define __aligned(x) __attribute__((__aligned__(x)))
#define __section(x) __attribute__((__section__(x)))
#define __printflike(fmtarg, firstvararg) \
    __attribute__((__format__(__printf__, fmtarg, firstvararg)))
#define __scanflike(fmtarg, firstvararg) \
    __attribute__((__format__(__scanf__, fmtarg, firstvararg)))
#define __predict_true(exp) __builtin_expect((exp) != 0, 1)
#define __predict_false(exp) __builtin_expect((exp) != 0, 0)
#define __unreachable() __builtin_unreachable()
#else
#define __dead
#define __pure
#define __constfunc
#define __unused
#define __used
#define __packed
#define __aligned(x)
#define __section(x)
#define __printflike(fmtarg, firstvararg)
#define __scanflike(fmtarg, firstvararg)
#define __predict_true(exp) (exp)
#define __predict_false(exp) (exp)
#define __unreachable() do {} while (0)
#endif

#ifndef __restrict
#define __restrict restrict
#endif

#ifndef __inline
#define __inline inline
#endif

#define __UNCONST(a) ((void *)(unsigned long)(const void *)(a))
#define __UNVOLATILE(a) ((void *)(unsigned long)(volatile void *)(a))
#define __DECONST(type, var) ((type)(unsigned long)(const void *)(var))
#define __arraycount(a) (sizeof(a) / sizeof((a)[0]))
#define __BIT(n) (((unsigned int)(n) >= 64U) ? 0ULL : (1ULL << (n)))
#define __BITS(m, n) \
    (((~0ULL) << ((m) >= (n) ? (n) : (m))) \
     & ((~0ULL) >> (63U - ((m) >= (n) ? (m) : (n)))))
#define __SHIFTIN(v, mask) (((unsigned long long)(v)) << __builtin_ctzll(mask))
#define __SHIFTOUT(v, mask) ((((unsigned long long)(v)) & (mask)) >> __builtin_ctzll(mask))

#define __RCSID(s)
#define __COPYRIGHT(s)
#define __FBSDID(s)
#define __SCCSID(s)
#define __KERNEL_RCSID(n, s)
#define __IDSTRING(name, string)
#define __nothing ((void)0)
#define __USE(a) ((void)(a))
#define __warn_references(sym, msg)
#ifndef __weak_alias
#define __weak_alias(alias, sym)
#endif
#ifndef __strong_alias
#define __strong_alias(alias, sym) __asm__(".globl " #alias "\n" #alias " = " #sym "\n");
#endif
#ifndef __GNUC_PREREQ__
#if defined(__GNUC__)
#define __GNUC_PREREQ__(x, y) \
    ((__GNUC__ == (x) && __GNUC_MINOR__ >= (y)) || (__GNUC__ > (x)))
#else
#define __GNUC_PREREQ__(x, y) 0
#endif
#endif

#endif
