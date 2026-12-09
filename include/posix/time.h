#ifndef _MICROS_POSIX_TIME_H
#define _MICROS_POSIX_TIME_H

#include <stddef.h>
#include <sys/types.h>

struct sigevent;

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID 3

#define TIMER_ABSTIME 1

#ifndef _MICROS_STRUCT_TIMESPEC_DEFINED
#define _MICROS_STRUCT_TIMESPEC_DEFINED
struct timespec {
    time_t tv_sec;
    long tv_nsec;
};
#endif

struct itimerspec {
    struct timespec it_interval;
    struct timespec it_value;
};

int clock_gettime(clockid_t clockid, struct timespec *tp);
int clock_settime(clockid_t clockid, const struct timespec *tp);
int clock_getres(clockid_t clockid, struct timespec *res);

int nanosleep(const struct timespec *rqtp, struct timespec *rmtp);
int clock_nanosleep(
    clockid_t clockid,
    int flags,
    const struct timespec *rqtp,
    struct timespec *rmtp
);

int timer_create(
    clockid_t clockid,
    struct sigevent *restrict sevp,
    timer_t *restrict timerid
);
int timer_settime(
    timer_t timerid,
    int flags,
    const struct itimerspec *restrict new_value,
    struct itimerspec *restrict old_value
);
int timer_gettime(timer_t timerid, struct itimerspec *curr_value);
int timer_getoverrun(timer_t timerid);
int timer_delete(timer_t timerid);

time_t time(time_t *tloc);

#endif
