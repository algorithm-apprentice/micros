#ifndef _MICROS_BSD_VIS_H
#define _MICROS_BSD_VIS_H

#include <stddef.h>
#include <sys/types.h>

#define VIS_OCTAL      0x0001
#define VIS_CSTYLE     0x0002
#define VIS_SP         0x0004
#define VIS_TAB        0x0008
#define VIS_NL         0x0010
#define VIS_WHITE      (VIS_SP | VIS_TAB | VIS_NL)
#define VIS_SAFE       0x0020
#define VIS_NOSLASH    0x0040
#define VIS_HTTP1808   0x0080
#define VIS_HTTPSTYLE  VIS_HTTP1808
#define VIS_MIMESTYLE  0x0100
#define VIS_HTTP1866   0x0200
#define VIS_NOESCAPE   0x0400
#define VIS_GLOB       0x1000
#define VIS_SHELL      0x2000
#define VIS_META       (VIS_WHITE | VIS_GLOB | VIS_SHELL)
#define VIS_NOLOCALE   0x4000
#define VIS_DQ         0x8000
#define VIS_ALL        0x10000

#define UNVIS_VALID     1
#define UNVIS_VALIDPUSH 2
#define UNVIS_NOCHAR    3
#define UNVIS_SYNBAD    (-1)
#define UNVIS_END       1

char *vis(char *dst, int c, int flag, int nextc);
char *nvis(char *dst, size_t dlen, int c, int flag, int nextc);
char *svis(char *dst, int c, int flag, int nextc, const char *extra);
char *snvis(char *dst, size_t dlen, int c, int flag, int nextc, const char *extra);
int strvis(char *dst, const char *src, int flag);
int strnvis(char *dst, size_t dlen, const char *src, int flag);
int strvisx(char *dst, const char *src, size_t len, int flag);
int strnvisx(char *dst, size_t dlen, const char *src, size_t len, int flag);
int strsvis(char *dst, const char *src, int flag, const char *extra);
int strsnvis(char *dst, size_t dlen, const char *src, int flag, const char *extra);
int stravis(char **dst, const char *src, int flag);
int strunvis(char *dst, const char *src);
int strnunvis(char *dst, size_t dlen, const char *src);
int unvis(char *cp, int c, int *astate, int flag);

#endif
