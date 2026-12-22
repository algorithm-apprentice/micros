#ifndef _MICROS_POSIX_TIME_H
#define _MICROS_POSIX_TIME_H

#include <stddef.h>
#include <sys/types.h>

struct sigevent;

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID 3

#define TIMER_RELTIME 0
#define TIMER_ABSTIME 1
#define CLOCKS_PER_SEC ((clock_t)1000000L)
#define TIME_UTC 1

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

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
    long tm_gmtoff;
    const char *tm_zone;
};

extern char *tzname[2];
extern long timezone;
extern int daylight;

int clock_gettime(clockid_t clockid, struct timespec *tp);
int clock_settime(clockid_t clockid, const struct timespec *tp);
int clock_getres(clockid_t clockid, struct timespec *res);
int clock_getcpuclockid(pid_t pid, clockid_t *clock_id);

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
clock_t clock(void);
double difftime(time_t time1, time_t time0);
void tzset(void);
struct tm *gmtime(const time_t *timer);
struct tm *gmtime_r(const time_t *restrict timer, struct tm *restrict result);
struct tm *localtime(const time_t *timer);
struct tm *localtime_r(const time_t *restrict timer, struct tm *restrict result);
time_t mktime(struct tm *timeptr);
time_t timegm(struct tm *timeptr);
char *asctime(const struct tm *timeptr);
char *asctime_r(const struct tm *restrict tm, char *restrict buf);
char *ctime(const time_t *timer);
char *ctime_r(const time_t *timer, char *buf);
int timespec_get(struct timespec *ts, int base);
#ifndef _MICROS_LOCALE_T_DEFINED
#define _MICROS_LOCALE_T_DEFINED
typedef struct __micros_locale *locale_t;
#endif

size_t strftime(
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr
);
size_t strftime_l(
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr,
    locale_t locale
);

extern int getdate_err;
char *strptime(const char *restrict buf, const char *restrict format, struct tm *restrict tm);
struct tm *getdate(const char *string);

typedef struct __micros_tz *timezone_t;
timezone_t tzalloc(const char *name);
void tzfree(timezone_t tz);
struct tm *localtime_rz(const timezone_t tz, const time_t *restrict timer, struct tm *restrict result);
size_t strftime_z(
    const timezone_t tz,
    char *restrict s,
    size_t maxsize,
    const char *restrict format,
    const struct tm *restrict timeptr
);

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
