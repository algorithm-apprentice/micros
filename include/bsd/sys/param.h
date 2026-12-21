#ifndef _MICROS_BSD_SYS_PARAM_H
#define _MICROS_BSD_SYS_PARAM_H

#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <sys/cdefs.h>
#include <sys/endian.h>
#include <sys/types.h>

#define BSD 199506
#define MAXPATHLEN PATH_MAX
#define MAXHOSTNAMELEN 256
#ifdef SYMLOOP_MAX
#define MAXSYMLINKS SYMLOOP_MAX
#else
#define MAXSYMLINKS _POSIX_SYMLOOP_MAX
#endif
#define MAXBSIZE 16384
#define DEV_BSIZE 512
#define DEV_BSHIFT 9
#define NBBY CHAR_BIT
#define NBPW ((int)sizeof(int))
#define NCARGS ARG_MAX
#define NOFILE OPEN_MAX
#ifndef SIZE_T_MAX
#define SIZE_T_MAX SIZE_MAX
#endif

#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif

#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#if defined(__GNUC__) || defined(__clang__)
#define roundup2(x, y) (((x) + ((y) - 1)) & (~((__typeof__((x) + (y)))(y) - 1)))
#else
#define roundup2(x, y) (((x) + ((y) - 1)) & (~((unsigned long long)(y) - 1ULL)))
#endif
#define rounddown(x, y) (((x) / (y)) * (y))
#define powerof2(x) ((((x) - 1) & (x)) == 0)

#define setbit(a, i) (((unsigned char *)(a))[(i) / NBBY] |= (unsigned char)(1U << ((i) % NBBY)))
#define clrbit(a, i) (((unsigned char *)(a))[(i) / NBBY] &= (unsigned char)~(1U << ((i) % NBBY)))
#define isset(a, i) ((((const unsigned char *)(a))[(i) / NBBY] & (1U << ((i) % NBBY))) != 0)
#define isclr(a, i) ((((const unsigned char *)(a))[(i) / NBBY] & (1U << ((i) % NBBY))) == 0)

#endif
