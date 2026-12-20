#ifndef _MICROS_BSD_ERR_H
#define _MICROS_BSD_ERR_H

#include <stdarg.h>
#include <sys/cdefs.h>

#ifndef __dead
#if defined(__GNUC__) || defined(__clang__)
#define __dead __attribute__((__noreturn__))
#else
#define __dead
#endif
#endif
#ifndef __printflike
#if defined(__GNUC__) || defined(__clang__)
#define __printflike(fmtarg, firstvararg) \
    __attribute__((__format__(__printf__, fmtarg, firstvararg)))
#else
#define __printflike(fmtarg, firstvararg)
#endif
#endif

__BEGIN_DECLS

__dead void err(int eval, const char *fmt, ...) __printflike(2, 3);
__dead void verr(int eval, const char *fmt, va_list ap) __printflike(2, 0);
__dead void errc(int eval, int code, const char *fmt, ...) __printflike(3, 4);
__dead void verrc(int eval, int code, const char *fmt, va_list ap) __printflike(3, 0);
__dead void errx(int eval, const char *fmt, ...) __printflike(2, 3);
__dead void verrx(int eval, const char *fmt, va_list ap) __printflike(2, 0);

void warn(const char *fmt, ...) __printflike(1, 2);
void vwarn(const char *fmt, va_list ap) __printflike(1, 0);
void warnc(int code, const char *fmt, ...) __printflike(2, 3);
void vwarnc(int code, const char *fmt, va_list ap) __printflike(2, 0);
void warnx(const char *fmt, ...) __printflike(1, 2);
void vwarnx(const char *fmt, va_list ap) __printflike(1, 0);

__END_DECLS

#endif
