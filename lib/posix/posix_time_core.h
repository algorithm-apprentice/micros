#ifndef PLIBC_LIB_POSIX_TIME_CORE_H
#define PLIBC_LIB_POSIX_TIME_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_TZ_NAME_CAPACITY = 32,
    PLIBC_TZ_NAME_MAX = PLIBC_TZ_NAME_CAPACITY - 1,
};

enum plibc_tz_rule_kind {
    PLIBC_TZ_RULE_NONE = 0,
    PLIBC_TZ_RULE_JULIAN_NO_LEAP = 1, /* Jn: 1..365 */
    PLIBC_TZ_RULE_JULIAN_ZERO = 2,    /* n: 0..365 */
    PLIBC_TZ_RULE_MWD = 3,            /* Mm.w.d */
};

struct plibc_tz_rule {
    enum plibc_tz_rule_kind kind;
    int month;     /* 1..12 for MWD */
    int week;      /* 1..5 for MWD */
    int wday;      /* 0..6 (Sun=0) for MWD */
    int day;       /* 1..365 for Jn, 0..365 for n */
    int64_t time;  /* seconds from 00:00:00 (may be negative or >= 86400) */
};

struct plibc_tz_state {
    char std_name[PLIBC_TZ_NAME_CAPACITY];
    char dst_name[PLIBC_TZ_NAME_CAPACITY];
    int64_t std_offset; /* seconds west of UTC (POSIX timezone convention) */
    int64_t dst_offset; /* seconds west of UTC */
    bool has_dst;
    struct plibc_tz_rule start_rule;
    struct plibc_tz_rule end_rule;
};

struct plibc_tm {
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

void plibc_tz_init_utc(struct plibc_tz_state *out);
void plibc_tz_parse(const char *tz_env, struct plibc_tz_state *out);
bool plibc_tz_eval(
    const struct plibc_tz_state *tz,
    int64_t utc_sec,
    int64_t *offset_west_out,
    const char **zone_out
);

int plibc_time_gmtime(int64_t utc_sec, struct plibc_tm *out);
int plibc_time_localtime(
    int64_t utc_sec,
    const struct plibc_tz_state *tz,
    struct plibc_tm *out
);
int plibc_time_timegm(struct plibc_tm *tm, int64_t *utc_out);
int plibc_time_mktime(
    struct plibc_tm *tm,
    const struct plibc_tz_state *tz,
    int64_t *utc_out
);
int plibc_time_asctime(const struct plibc_tm *tm, char *buf, size_t buf_size);
size_t plibc_time_strftime(
    char *buf,
    size_t maxsize,
    const char *fmt,
    const struct plibc_tm *tm,
    const struct plibc_tz_state *tz
);

#endif
