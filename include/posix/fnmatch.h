#ifndef _MICROS_POSIX_FNMATCH_H
#define _MICROS_POSIX_FNMATCH_H

#define FNM_NOMATCH 1
#define FNM_PATHNAME (1 << 0)
#define FNM_PERIOD (1 << 1)
#define FNM_NOESCAPE (1 << 2)
#define FNM_CASEFOLD (1 << 3)

int fnmatch(const char *pattern, const char *string, int flags);

#endif
