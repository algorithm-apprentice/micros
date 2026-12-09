#include "lib/posix/posix_core.h"
#include "lib/posix/posix_time_core.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

#define EXPECT_STR_EQ(got, want)                                                               \
    do {                                                                                       \
        const char *_g = (got);                                                                \
        const char *_w = (want);                                                               \
        if (_g == NULL || strcmp(_g, _w) != 0) {                                               \
            fprintf(stderr, "FAIL %s:%d: got='%s' want='%s'\n", __FILE__, __LINE__,            \
                    _g ? _g : "(null)", _w);                                                   \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

static void test_gmtime_and_timegm_known_dates(void)
{
    struct micros_tm tm;
    int64_t t = 0;

    /* Epoch 0: 1970-01-01 00:00:00 Thu */
    EXPECT_TRUE(micros_time_gmtime(0, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 70 && tm.tm_mon == 0 && tm.tm_mday == 1);
    EXPECT_TRUE(tm.tm_hour == 0 && tm.tm_min == 0 && tm.tm_sec == 0);
    EXPECT_TRUE(tm.tm_wday == 4 && tm.tm_yday == 0 && tm.tm_isdst == 0);
    EXPECT_TRUE(tm.tm_gmtoff == 0 && strcmp(tm.tm_zone, "UTC") == 0);
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0 && t == 0);

    /* -1: 1969-12-31 23:59:59 Wed */
    EXPECT_TRUE(micros_time_gmtime(-1, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31);
    EXPECT_TRUE(tm.tm_hour == 23 && tm.tm_min == 59 && tm.tm_sec == 59);
    EXPECT_TRUE(tm.tm_wday == 3 && tm.tm_yday == 364);
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0 && t == -1);

    /* -86400: 1969-12-31 00:00:00 Wed */
    EXPECT_TRUE(micros_time_gmtime(-86400, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 69 && tm.tm_mon == 11 && tm.tm_mday == 31);
    EXPECT_TRUE(tm.tm_hour == 0 && tm.tm_min == 0 && tm.tm_sec == 0);
    EXPECT_TRUE(tm.tm_wday == 3 && tm.tm_yday == 364);

    /* 1900 is NOT a leap year: 1900-02-28 + 1 day == 1900-03-01 */
    tm = (struct micros_tm){.tm_year = 0, .tm_mon = 1, .tm_mday = 28, .tm_hour = 12};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0);
    EXPECT_TRUE(tm.tm_wday == 3 && tm.tm_yday == 58);
    EXPECT_TRUE(micros_time_gmtime(t + 86400, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 0 && tm.tm_mon == 2 && tm.tm_mday == 1 && tm.tm_yday == 59);

    /* 2000 IS a leap year: 2000-02-29 Tue, yday 59 */
    tm = (struct micros_tm){.tm_year = 100, .tm_mon = 1, .tm_mday = 29};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0);
    EXPECT_TRUE(tm.tm_year == 100 && tm.tm_mon == 1 && tm.tm_mday == 29);
    EXPECT_TRUE(tm.tm_wday == 2 && tm.tm_yday == 59);

    /* 2024-02-29 Thu, yday 59 */
    tm = (struct micros_tm){.tm_year = 124, .tm_mon = 1, .tm_mday = 29, .tm_hour = 15, .tm_min = 30};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0 && t == 1709220600LL);
    EXPECT_TRUE(tm.tm_wday == 4 && tm.tm_yday == 59);

    /* Post-Y2038: 2147483648 == 2038-01-19 03:14:08 Tue */
    EXPECT_TRUE(micros_time_gmtime(2147483648LL, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 138 && tm.tm_mon == 0 && tm.tm_mday == 19);
    EXPECT_TRUE(tm.tm_hour == 3 && tm.tm_min == 14 && tm.tm_sec == 8 && tm.tm_wday == 2);

    /* 2100 is NOT a leap year; 2400 IS a leap year */
    tm = (struct micros_tm){.tm_year = 200, .tm_mon = 1, .tm_mday = 29};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0);
    EXPECT_TRUE(tm.tm_year == 200 && tm.tm_mon == 2 && tm.tm_mday == 1);
    tm = (struct micros_tm){.tm_year = 500, .tm_mon = 1, .tm_mday = 29};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0);
    EXPECT_TRUE(tm.tm_year == 500 && tm.tm_mon == 1 && tm.tm_mday == 29);

    /* 9999-12-31 23:59:59 Fri */
    tm = (struct micros_tm){
        .tm_year = 9999 - 1900, .tm_mon = 11, .tm_mday = 31,
        .tm_hour = 23, .tm_min = 59, .tm_sec = 59,
    };
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == 0 && t == 253402300799LL);
    EXPECT_TRUE(tm.tm_wday == 5 && tm.tm_yday == 364);

    /* Overflow checks */
    EXPECT_TRUE(micros_time_gmtime(INT64_MAX, &tm) == MICROS_POSIX_EOVERFLOW);
    EXPECT_TRUE(micros_time_gmtime(INT64_MIN, &tm) == MICROS_POSIX_EOVERFLOW);
    tm = (struct micros_tm){.tm_year = INT_MAX, .tm_mon = 24, .tm_mday = 1};
    EXPECT_TRUE(micros_time_timegm(&tm, &t) == MICROS_POSIX_EOVERFLOW);
}

static void test_continuous_day_roundtrip(void)
{
    /* Sweep every single day from 1968-01-01 to 2040-12-31 (~26,663 days). */
    struct micros_tm start = {.tm_year = 68, .tm_mon = 0, .tm_mday = 1, .tm_hour = 12};
    int64_t t = 0;

    EXPECT_TRUE(micros_time_timegm(&start, &t) == 0);
    int prev_wday = start.tm_wday;
    int prev_year = start.tm_year;
    int prev_yday = start.tm_yday;

    for (int d = 1; d <= 26663; ++d) {
        struct micros_tm cur;
        int64_t back = 0;

        t += 86400;
        EXPECT_TRUE(micros_time_gmtime(t, &cur) == 0);
        EXPECT_TRUE(cur.tm_hour == 12 && cur.tm_min == 0 && cur.tm_sec == 0);
        EXPECT_TRUE(cur.tm_wday == (prev_wday + 1) % 7);
        if (cur.tm_year == prev_year) {
            EXPECT_TRUE(cur.tm_yday == prev_yday + 1);
        } else {
            EXPECT_TRUE(cur.tm_year == prev_year + 1 && cur.tm_yday == 0);
        }
        EXPECT_TRUE(micros_time_timegm(&cur, &back) == 0 && back == t);
        prev_wday = cur.tm_wday;
        prev_year = cur.tm_year;
        prev_yday = cur.tm_yday;
    }
}

static void test_tz_parsing_and_dst(void)
{
    struct micros_tz_state tz;
    struct micros_tm tm;
    int64_t utc = 0;

    /* Default UTC */
    micros_tz_parse(NULL, &tz);
    EXPECT_STR_EQ(tz.std_name, "UTC");
    EXPECT_TRUE(!tz.has_dst && tz.std_offset == 0);

    micros_tz_parse(":GMT", &tz);
    EXPECT_STR_EQ(tz.std_name, "GMT");
    EXPECT_TRUE(!tz.has_dst && tz.std_offset == 0);

    /* Fixed non-integer offset: India IST-5:30 (+0530 -> west = -19800) */
    micros_tz_parse("IST-5:30", &tz);
    EXPECT_STR_EQ(tz.std_name, "IST");
    EXPECT_TRUE(!tz.has_dst && tz.std_offset == -19800);
    EXPECT_TRUE(micros_time_localtime(0, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 70 && tm.tm_mon == 0 && tm.tm_mday == 1);
    EXPECT_TRUE(tm.tm_hour == 5 && tm.tm_min == 30 && tm.tm_gmtoff == 19800);
    EXPECT_STR_EQ(tm.tm_zone, "IST");

    /* Quoted angle-bracket zone name: <+08>-8 */
    micros_tz_parse("<+08>-8", &tz);
    EXPECT_STR_EQ(tz.std_name, "+08");
    EXPECT_TRUE(!tz.has_dst && tz.std_offset == -28800);

    /* Malformed TZ falls back safely to UTC */
    micros_tz_parse("123invalid", &tz);
    EXPECT_STR_EQ(tz.std_name, "UTC");
    EXPECT_TRUE(!tz.has_dst && tz.std_offset == 0);

    /* Northern hemisphere DST: EST5EDT,M3.2.0,M11.1.0 */
    micros_tz_parse("EST5EDT,M3.2.0,M11.1.0", &tz);
    EXPECT_STR_EQ(tz.std_name, "EST");
    EXPECT_STR_EQ(tz.dst_name, "EDT");
    EXPECT_TRUE(tz.has_dst && tz.std_offset == 18000 && tz.dst_offset == 14400);

    /* 2026-03-08 06:59:59 UTC == 2026-03-08 01:59:59 EST (1s before spring-forward) */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 2, .tm_mday = 8, .tm_hour = 6, .tm_min = 59, .tm_sec = 59,
    };
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_hour == 1 && tm.tm_min == 59 && tm.tm_sec == 59);
    EXPECT_TRUE(tm.tm_isdst == 0 && tm.tm_gmtoff == -18000);
    EXPECT_STR_EQ(tm.tm_zone, "EST");

    /* +1 second -> 2026-03-08 07:00:00 UTC == 2026-03-08 03:00:00 EDT */
    EXPECT_TRUE(micros_time_localtime(utc + 1, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_hour == 3 && tm.tm_min == 0 && tm.tm_sec == 0);
    EXPECT_TRUE(tm.tm_isdst == 1 && tm.tm_gmtoff == -14400);
    EXPECT_STR_EQ(tm.tm_zone, "EDT");

    /* 2026-11-01 05:59:59 UTC == 2026-11-01 01:59:59 EDT (1s before fall-back) */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 10, .tm_mday = 1, .tm_hour = 5, .tm_min = 59, .tm_sec = 59,
    };
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_hour == 1 && tm.tm_min == 59 && tm.tm_sec == 59 && tm.tm_isdst == 1);
    EXPECT_STR_EQ(tm.tm_zone, "EDT");

    /* +1 second -> 2026-11-01 06:00:00 UTC == 2026-11-01 01:00:00 EST */
    EXPECT_TRUE(micros_time_localtime(utc + 1, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_hour == 1 && tm.tm_min == 0 && tm.tm_sec == 0 && tm.tm_isdst == 0);
    EXPECT_STR_EQ(tm.tm_zone, "EST");

    /* Southern hemisphere DST: AEST-10AEDT,M10.1.0,M4.1.0/3 */
    micros_tz_parse("AEST-10AEDT,M10.1.0,M4.1.0/3", &tz);
    EXPECT_TRUE(tz.has_dst && tz.std_offset == -36000 && tz.dst_offset == -39600);

    /* 2026-12-31 15:00:00 UTC -> 2027-01-01 02:00:00 AEDT (year boundary + DST!) */
    tm = (struct micros_tm){.tm_year = 126, .tm_mon = 11, .tm_mday = 31, .tm_hour = 15};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_year == 127 && tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_hour == 2);
    EXPECT_TRUE(tm.tm_isdst == 1 && tm.tm_gmtoff == 39600);
    EXPECT_STR_EQ(tm.tm_zone, "AEDT");

    /* 2026-04-04 15:59:59 UTC -> 2026-04-05 02:59:59 AEDT; +1s -> 02:00:00 AEST */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 3, .tm_mday = 4, .tm_hour = 15, .tm_min = 59, .tm_sec = 59,
    };
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_mday == 5 && tm.tm_hour == 2 && tm.tm_min == 59 && tm.tm_isdst == 1);
    EXPECT_TRUE(micros_time_localtime(utc + 1, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_mday == 5 && tm.tm_hour == 2 && tm.tm_min == 0 && tm.tm_isdst == 0);

    /* 2026-07-01 00:00:00 UTC -> AEST (winter in southern hemisphere) */
    tm = (struct micros_tm){.tm_year = 126, .tm_mon = 6, .tm_mday = 1};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0);
    EXPECT_TRUE(tm.tm_hour == 10 && tm.tm_isdst == 0 && tm.tm_gmtoff == 36000);

    /* Jn rule: J60 is ALWAYS March 1 (even in leap year 2024) */
    micros_tz_parse("TST0TDT,J60/2,J305/2", &tz);
    tm = (struct micros_tm){.tm_year = 124, .tm_mon = 1, .tm_mday = 29, .tm_hour = 12};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0 && tm.tm_isdst == 0);
    tm = (struct micros_tm){.tm_year = 124, .tm_mon = 2, .tm_mday = 1, .tm_hour = 2};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0 && tm.tm_isdst == 1);

    /* 0-based n rule: day 59 is Feb 29 in leap year 2024 */
    micros_tz_parse("TST0TDT,59/2,304/2", &tz);
    tm = (struct micros_tm){.tm_year = 124, .tm_mon = 1, .tm_mday = 29, .tm_hour = 2};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0 && tm.tm_isdst == 1);

    /* All-year DST rule: 0/0,J365/25 */
    micros_tz_parse("EST5EDT,0/0,J365/25", &tz);
    tm = (struct micros_tm){.tm_year = 126, .tm_mon = 0, .tm_mday = 1, .tm_hour = 5};
    EXPECT_TRUE(micros_time_timegm(&tm, &utc) == 0);
    EXPECT_TRUE(micros_time_localtime(utc, &tz, &tm) == 0 && tm.tm_isdst == 1);
}

static void test_mktime_normalization_gap_and_fold(void)
{
    struct micros_tz_state tz;
    struct micros_tm tm;
    int64_t t1 = 0;
    int64_t t2 = 0;

    micros_tz_parse("EST5EDT,M3.2.0,M11.1.0", &tz);

    /* Out-of-range field normalization: 2026-00-00 25:61:61 -> 2025-12-31 + 1d 2h 2m 1s = 2026-01-01 02:02:01 */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 0, .tm_mday = 0,
        .tm_hour = 25, .tm_min = 61, .tm_sec = 61, .tm_isdst = -1,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &t1) == 0);
    EXPECT_TRUE(tm.tm_year == 126 && tm.tm_mon == 0 && tm.tm_mday == 1);
    EXPECT_TRUE(tm.tm_hour == 2 && tm.tm_min == 2 && tm.tm_sec == 1 && tm.tm_isdst == 0);

    /* Negative month & hour normalization: 2026, mon=-1 (Dec 2025), mday=1, hour=-2 -> 2025-11-30 22:00 */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = -1, .tm_mday = 1, .tm_hour = -2, .tm_isdst = -1,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &t1) == 0);
    EXPECT_TRUE(tm.tm_year == 125 && tm.tm_mon == 10 && tm.tm_mday == 30 && tm.tm_hour == 22);

    /* Spring-forward gap: 2026-03-08 02:30:00 with tm_isdst=-1 -> normalizes to 03:30:00 EDT */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 2, .tm_mday = 8, .tm_hour = 2, .tm_min = 30, .tm_isdst = -1,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &t1) == 0);
    EXPECT_TRUE(tm.tm_hour == 3 && tm.tm_min == 30 && tm.tm_isdst == 1);

    /* Fall-back fold: 2026-11-01 01:30:00 -> isdst=1 (EDT) is 3600s earlier than isdst=0 (EST) */
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 10, .tm_mday = 1, .tm_hour = 1, .tm_min = 30, .tm_isdst = 1,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &t1) == 0 && tm.tm_isdst == 1);
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 10, .tm_mday = 1, .tm_hour = 1, .tm_min = 30, .tm_isdst = 0,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &t2) == 0 && tm.tm_isdst == 0);
    EXPECT_TRUE(t2 - t1 == 3600);
}

static void test_asctime_and_strftime(void)
{
    struct micros_tz_state tz;
    struct micros_tm tm;
    char buf[128];
    int64_t utc = 0;

    /* Epoch asctime */
    EXPECT_TRUE(micros_time_gmtime(0, &tm) == 0);
    EXPECT_TRUE(micros_time_asctime(&tm, buf, sizeof(buf)) == 0);
    EXPECT_STR_EQ(buf, "Thu Jan  1 00:00:00 1970\n");
    EXPECT_TRUE(micros_time_asctime(&tm, buf, 25) == MICROS_POSIX_EINVAL);

    /* Full specifier verification on 2026-07-04 14:05:09 EDT (Saturday, yday=184, ISO 2026-W27) */
    micros_tz_parse("EST5EDT,M3.2.0,M11.1.0", &tz);
    tm = (struct micros_tm){
        .tm_year = 126, .tm_mon = 6, .tm_mday = 4,
        .tm_hour = 14, .tm_min = 5, .tm_sec = 9, .tm_isdst = -1,
    };
    EXPECT_TRUE(micros_time_mktime(&tm, &tz, &utc) == 0);
    EXPECT_TRUE(micros_time_asctime(&tm, buf, sizeof(buf)) == 0);
    EXPECT_STR_EQ(buf, "Sat Jul  4 14:05:09 2026\n");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%a|%A|%b|%h|%B", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "Sat|Saturday|Jul|Jul|July");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%c", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "Sat Jul  4 14:05:09 2026");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%C|%Y|%y|%m|%d|%e|%j", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "20|2026|26|07|04| 4|185");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%F|%D|%x|%X|%T|%R|%r|%I|%p", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "2026-07-04|07/04/26|07/04/26|14:05:09|14:05:09|14:05|02:05:09 PM|02|PM");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%u|%w|%U|%W|%G-%g-W%V", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "6|6|26|26|2026-26-W27");

    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%z|%Z|%EY|%Od|%%|%n|%t", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, "-0400|EDT|2026|04|%|\n|\t");

    /* POSIX.1-2024 %s matches mktime epoch seconds */
    char want_s[32];
    (void)snprintf(want_s, sizeof(want_s), "%lld", (long long)utc);
    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%s", &tm, &tz) > 0);
    EXPECT_STR_EQ(buf, want_s);

    /* ISO-8601 week boundary dates */
    struct {
        int year;
        int mon;
        int mday;
        const char *want;
    } iso_cases[] = {
        {2005, 1, 1, "2004-W53-6"},
        {2005, 1, 3, "2005-W01-1"},
        {2008, 12, 29, "2009-W01-1"},
        {2020, 12, 31, "2020-W53-4"},
        {2021, 1, 1, "2020-W53-5"},
        {2021, 1, 4, "2021-W01-1"},
    };
    for (size_t i = 0; i < sizeof(iso_cases) / sizeof(iso_cases[0]); ++i) {
        struct micros_tm tcase = {
            .tm_year = iso_cases[i].year - 1900,
            .tm_mon = iso_cases[i].mon - 1,
            .tm_mday = iso_cases[i].mday,
        };
        int64_t ignored = 0;

        EXPECT_TRUE(micros_time_timegm(&tcase, &ignored) == 0);
        EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%G-W%V-%u", &tcase, NULL) > 0);
        EXPECT_STR_EQ(buf, iso_cases[i].want);
    }

    /* tm_isdst < 0 suppresses %z and %Z; hand-built struct with tm_zone==NULL uses tz */
    struct micros_tm hand = {.tm_year = 126, .tm_mon = 0, .tm_mday = 15, .tm_isdst = -1};
    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "[%z|%Z]", &hand, &tz) == 3);
    EXPECT_STR_EQ(buf, "[|]");
    hand.tm_isdst = 0;
    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "[%z|%Z]", &hand, &tz) > 0);
    EXPECT_STR_EQ(buf, "[-0500|EST]");

    /* Buffer boundary & truncation */
    EXPECT_TRUE(micros_time_strftime(buf, 11, "%F", &tm, &tz) == 10);
    EXPECT_STR_EQ(buf, "2026-07-04");
    EXPECT_TRUE(micros_time_strftime(buf, 10, "%F", &tm, &tz) == 0);
    EXPECT_TRUE(micros_time_strftime(buf, 0, "%F", &tm, &tz) == 0);
    buf[0] = 'X';
    EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "", &tm, &tz) == 0 && buf[0] == '\0');

    /* Regression: tz == NULL returns non-dangling static tm_zone ("UTC"). */
    {
        struct micros_tm null_tz_tm;
        struct micros_tz_state clobber_tz;
        int64_t back_utc = 0;

        EXPECT_TRUE(micros_time_localtime(0, NULL, &null_tz_tm) == 0);
        micros_tz_parse("EST5EDT,M3.2.0,M11.1.0", &clobber_tz);
        EXPECT_TRUE(null_tz_tm.tm_zone != NULL);
        EXPECT_STR_EQ(null_tz_tm.tm_zone, "UTC");

        null_tz_tm.tm_mday = 2;
        EXPECT_TRUE(micros_time_mktime(&null_tz_tm, NULL, &back_utc) == 0 && back_utc == 86400);
        micros_tz_parse("AEST-10AEDT,M10.1.0,M4.1.0/3", &clobber_tz);
        EXPECT_TRUE(null_tz_tm.tm_zone != NULL);
        EXPECT_STR_EQ(null_tz_tm.tm_zone, "UTC");
    }

    /* Regression: extreme out-of-range tm_wday/tm_yday must not trigger signed overflow UB,
     * and %Y / %G format negative years identically. */
    {
        struct micros_tm extreme = {
            .tm_year = -1901, .tm_mon = 6, .tm_mday = 4,
            .tm_wday = INT_MIN, .tm_yday = INT_MAX,
        };

        EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%u|%U|%W|%G|%g|%V", &extreme, NULL) > 0);
        extreme.tm_yday = INT_MIN;
        EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%u|%U|%W|%G|%g|%V", &extreme, NULL) > 0);

        struct micros_tm neg_yr = {
            .tm_year = -1901, .tm_mon = 5, .tm_mday = 15, .tm_wday = 2, .tm_yday = 165,
        };
        EXPECT_TRUE(micros_time_strftime(buf, sizeof(buf), "%Y|%G", &neg_yr, NULL) > 0);
        EXPECT_STR_EQ(buf, "-0001|-0001");
    }
}

int main(void)
{
    test_gmtime_and_timegm_known_dates();
    test_continuous_day_roundtrip();
    test_tz_parsing_and_dst();
    test_mktime_normalization_gap_and_fold();
    test_asctime_and_strftime();

    if (g_failures != 0) {
        fprintf(stderr, "posix_time_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("posix_time_test: all assertions passed\n");
    return 0;
}
