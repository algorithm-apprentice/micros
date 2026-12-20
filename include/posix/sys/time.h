#ifndef _MICROS_POSIX_SYS_TIME_H
#define _MICROS_POSIX_SYS_TIME_H

#include <sys/types.h>

#define ITIMER_REAL 0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF 2

struct timeval {
    time_t tv_sec;
    suseconds_t tv_usec;
};

struct itimerval {
    struct timeval it_interval;
    struct timeval it_value;
};

int gettimeofday(struct timeval *restrict tv, void *restrict tz);
int setitimer(
    int which,
    const struct itimerval *restrict new_value,
    struct itimerval *restrict old_value
);
int getitimer(int which, struct itimerval *curr_value);
int utimes(const char *path, const struct timeval times[2]);

#endif
