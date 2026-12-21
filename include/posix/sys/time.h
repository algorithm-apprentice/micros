#ifndef _MICROS_POSIX_SYS_TIME_H
#define _MICROS_POSIX_SYS_TIME_H

#include <sys/types.h>
#include <time.h>

#define ITIMER_REAL 0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF 2

struct timeval {
    time_t tv_sec;
    suseconds_t tv_usec;
};

struct timezone {
    int tz_minuteswest;
    int tz_dsttime;
};

struct itimerval {
    struct timeval it_interval;
    struct timeval it_value;
};

int gettimeofday(struct timeval *restrict tv, void *restrict tz);
int settimeofday(const struct timeval *tv, const void *tz);
int adjtime(const struct timeval *delta, struct timeval *olddelta);
int setitimer(
    int which,
    const struct itimerval *restrict new_value,
    struct itimerval *restrict old_value
);
int getitimer(int which, struct itimerval *curr_value);
int utimes(const char *path, const struct timeval times[2]);
int lutimes(const char *path, const struct timeval times[2]);
int futimes(int fd, const struct timeval times[2]);

#define TIMEVAL_TO_TIMESPEC(tv, ts) \
    do { \
        (ts)->tv_sec = (tv)->tv_sec; \
        (ts)->tv_nsec = (long)(tv)->tv_usec * 1000L; \
    } while (0)
#define TIMESPEC_TO_TIMEVAL(tv, ts) \
    do { \
        (tv)->tv_sec = (ts)->tv_sec; \
        (tv)->tv_usec = (suseconds_t)((ts)->tv_nsec / 1000L); \
    } while (0)

#define timerisset(tvp) ((tvp)->tv_sec != 0 || (tvp)->tv_usec != 0)
#define timerclear(tvp) ((tvp)->tv_sec = (tvp)->tv_usec = 0)
#define timercmp(tvp, uvp, cmp) \
    (((tvp)->tv_sec == (uvp)->tv_sec) \
        ? ((tvp)->tv_usec cmp (uvp)->tv_usec) \
        : ((tvp)->tv_sec cmp (uvp)->tv_sec))
#define timeradd(tvp, uvp, vvp) \
    do { \
        (vvp)->tv_sec = (tvp)->tv_sec + (uvp)->tv_sec; \
        (vvp)->tv_usec = (tvp)->tv_usec + (uvp)->tv_usec; \
        if ((vvp)->tv_usec >= 1000000L) { \
            (vvp)->tv_sec++; \
            (vvp)->tv_usec -= 1000000L; \
        } \
    } while (0)
#define timersub(tvp, uvp, vvp) \
    do { \
        (vvp)->tv_sec = (tvp)->tv_sec - (uvp)->tv_sec; \
        (vvp)->tv_usec = (tvp)->tv_usec - (uvp)->tv_usec; \
        if ((vvp)->tv_usec < 0) { \
            (vvp)->tv_sec--; \
            (vvp)->tv_usec += 1000000L; \
        } \
    } while (0)

#ifndef timespeccmp
#define timespecisset(tsp) ((tsp)->tv_sec != 0 || (tsp)->tv_nsec != 0)
#define timespecclear(tsp) ((tsp)->tv_sec = (tsp)->tv_nsec = 0)
#define timespeccmp(tsp, usp, cmp) \
    (((tsp)->tv_sec == (usp)->tv_sec) \
        ? ((tsp)->tv_nsec cmp (usp)->tv_nsec) \
        : ((tsp)->tv_sec cmp (usp)->tv_sec))
#define timespecadd(tsp, usp, vsp) \
    do { \
        (vsp)->tv_sec = (tsp)->tv_sec + (usp)->tv_sec; \
        (vsp)->tv_nsec = (tsp)->tv_nsec + (usp)->tv_nsec; \
        if ((vsp)->tv_nsec >= 1000000000L) { \
            (vsp)->tv_sec++; \
            (vsp)->tv_nsec -= 1000000000L; \
        } \
    } while (0)
#define timespecsub(tsp, usp, vsp) \
    do { \
        (vsp)->tv_sec = (tsp)->tv_sec - (usp)->tv_sec; \
        (vsp)->tv_nsec = (tsp)->tv_nsec - (usp)->tv_nsec; \
        if ((vsp)->tv_nsec < 0) { \
            (vsp)->tv_sec--; \
            (vsp)->tv_nsec += 1000000000L; \
        } \
    } while (0)
#endif

#endif
