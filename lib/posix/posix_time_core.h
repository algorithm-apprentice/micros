#ifndef MICROS_LIB_POSIX_TIME_CORE_H
#define MICROS_LIB_POSIX_TIME_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_TZ_NAME_CAPACITY = 32,
    MICROS_TZ_NAME_MAX = MICROS_TZ_NAME_CAPACITY - 1,
};

enum micros_tz_rule_kind {
    MICROS_TZ_RULE_NONE = 0,
    MICROS_TZ_RULE_JULIAN_NO_LEAP = 1, /* Jn: 1..365 */
    MICROS_TZ_RULE_JULIAN_ZERO = 2,    /* n: 0..365 */
    MICROS_TZ_RULE_MWD = 3,            /* Mm.w.d */
};

struct micros_tz_rule {
    enum micros_tz_rule_kind kind;
    int month;     /* 1..12 for MWD */
    int week;      /* 1..5 for MWD */
    int wday;      /* 0..6 (Sun=0) for MWD */
    int day;       /* 1..365 for Jn, 0..365 for n */
    int64_t time;  /* seconds from 00:00:00 (may be negative or >= 86400) */
};

struct micros_tz_state {
    char std_name[MICROS_TZ_NAME_CAPACITY];
    char dst_name[MICROS_TZ_NAME_CAPACITY];
    int64_t std_offset; /* seconds west of UTC (POSIX timezone convention) */
    int64_t dst_offset; /* seconds west of UTC */
    bool has_dst;
    struct micros_tz_rule start_rule;
    struct micros_tz_rule end_rule;
};

struct micros_tm {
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

void micros_tz_init_utc(struct micros_tz_state *out);
void micros_tz_parse(const char *tz_env, struct micros_tz_state *out);
bool micros_tz_eval(
    const struct micros_tz_state *tz,
    int64_t utc_sec,
    int64_t *offset_west_out,
    const char **zone_out
);

int micros_time_gmtime(int64_t utc_sec, struct micros_tm *out);
int micros_time_localtime(
    int64_t utc_sec,
    const struct micros_tz_state *tz,
    struct micros_tm *out
);
int micros_time_timegm(struct micros_tm *tm, int64_t *utc_out);
int micros_time_mktime(
    struct micros_tm *tm,
    const struct micros_tz_state *tz,
    int64_t *utc_out
);
int micros_time_asctime(const struct micros_tm *tm, char *buf, size_t buf_size);
size_t micros_time_strftime(
    char *buf,
    size_t maxsize,
    const char *fmt,
    const struct micros_tm *tm,
    const struct micros_tz_state *tz
);

#endif
