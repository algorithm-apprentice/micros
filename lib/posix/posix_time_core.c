#include "lib/posix/posix_time_core.h"

#include "lib/posix/posix_core.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PT_SECS_PER_MIN = 60,
    PT_SECS_PER_HOUR = 3600,
    PT_SECS_PER_DAY = 86400,
};

/* Safe day bounds around INT32_MIN/MAX years (~ +/- 7.84e11 days). */
static const int64_t PT_MAX_ABS_DAYS = INT64_C(800000000000);

static const char *const pt_wday_abbr[7] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat",
};

static const char *const pt_wday_full[7] = {
    "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
};

static const char *const pt_mon_abbr[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
};

static const char *const pt_mon_full[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December",
};

static const int pt_month_days[12] = {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
};

static bool pt_is_leap_year(int64_t y)
{
    return (y % 4 == 0) && (y % 100 != 0 || y % 400 == 0);
}

static int pt_days_in_month(int64_t y, int mon1)
{
    if (mon1 == 2 && pt_is_leap_year(y)) {
        return 29;
    }
    return pt_month_days[mon1 - 1];
}

static int64_t pt_floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    int64_t r = a % b;

    if (r < 0) {
        --q;
    }
    return q;
}

static int64_t pt_days_from_civil(int64_t y, int m, int d)
{
    int64_t yr = y - (m <= 2 ? 1 : 0);
    int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    uint64_t yoe = (uint64_t)(yr - era * 400);
    uint64_t mp = (uint64_t)(m > 2 ? m - 3 : m + 9);
    uint64_t doy = (153U * mp + 2U) / 5U + (uint64_t)(d - 1);
    uint64_t doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;

    return era * 146097 + (int64_t)doe - 719468;
}

static void pt_civil_from_days(
    int64_t days,
    int64_t *year_out,
    int *mon_out,
    int *mday_out,
    int *yday_out
)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    uint64_t mp = (5U * doy + 2U) / 153U;
    uint64_t d = doy - (153U * mp + 2U) / 5U + 1U;
    uint64_t m = mp < 10U ? mp + 3U : mp - 9U;
    int yday;

    if (m <= 2U) {
        ++y;
        yday = (int)(doy - 306U);
    } else {
        yday = (int)doy + 59 + (pt_is_leap_year(y) ? 1 : 0);
    }
    *year_out = y;
    *mon_out = (int)m;
    *mday_out = (int)d;
    *yday_out = yday;
}

static int pt_wday_from_days(int64_t days)
{
    int rem = (int)(days % 7);

    return (rem + 11) % 7;
}

static bool pt_add_i64(int64_t a, int64_t b, int64_t *out)
{
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) {
        return false;
    }
    *out = a + b;
    return true;
}

static bool pt_sub_i64(int64_t a, int64_t b, int64_t *out)
{
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) {
        return false;
    }
    *out = a - b;
    return true;
}

static bool pt_mul_i64(int64_t a, int64_t b, int64_t *out)
{
    if (a == 0 || b == 0) {
        *out = 0;
        return true;
    }
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) {
                return false;
            }
        } else {
            if (b < INT64_MIN / a) {
                return false;
            }
        }
    } else {
        if (b > 0) {
            if (a < INT64_MIN / b) {
                return false;
            }
        } else {
            if (a < INT64_MAX / b) {
                return false;
            }
        }
    }
    *out = a * b;
    return true;
}

static bool pt_is_alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool pt_is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static void pt_copy_str(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n = len < cap - 1U ? len : cap - 1U;

    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
    dst[n] = '\0';
}

static bool pt_parse_uint(const char **p_io, int max_digits, int *out)
{
    const char *p = *p_io;
    int val = 0;
    int digits = 0;

    while (pt_is_digit(*p)) {
        if (digits >= max_digits) {
            return false;
        }
        val = val * 10 + (*p - '0');
        ++p;
        ++digits;
    }
    if (digits == 0) {
        return false;
    }
    *p_io = p;
    *out = val;
    return true;
}

static bool pt_parse_tz_name(const char **p_io, char out[MICROS_TZ_NAME_CAPACITY])
{
    const char *p = *p_io;
    size_t len = 0;

    if (*p == '<') {
        const char *start = p + 1;

        ++p;
        while (*p != '\0' && *p != '>') {
            if (!(pt_is_alpha(*p) || pt_is_digit(*p) || *p == '+' || *p == '-')) {
                return false;
            }
            ++p;
            ++len;
        }
        if (*p != '>' || len < 3U) {
            return false;
        }
        pt_copy_str(out, MICROS_TZ_NAME_CAPACITY, start, len);
        *p_io = p + 1;
        return true;
    }
    {
        const char *start = p;

        while (pt_is_alpha(*p)) {
            ++p;
            ++len;
        }
        if (len < 3U) {
            return false;
        }
        pt_copy_str(out, MICROS_TZ_NAME_CAPACITY, start, len);
        *p_io = p;
        return true;
    }
}

static bool pt_parse_hms(const char **p_io, int max_hour, int64_t *sec_out)
{
    const char *p = *p_io;
    int sign = 1;
    int hh = 0;
    int mm = 0;
    int ss = 0;

    if (*p == '+') {
        ++p;
    } else if (*p == '-') {
        sign = -1;
        ++p;
    }
    if (!pt_parse_uint(&p, 3, &hh) || hh > max_hour) {
        return false;
    }
    if (*p == ':') {
        ++p;
        if (!pt_parse_uint(&p, 2, &mm) || mm > 59) {
            return false;
        }
        if (*p == ':') {
            ++p;
            if (!pt_parse_uint(&p, 2, &ss) || ss > 59) {
                return false;
            }
        }
    }
    *p_io = p;
    *sec_out = (int64_t)sign * ((int64_t)hh * PT_SECS_PER_HOUR + (int64_t)mm * PT_SECS_PER_MIN + (int64_t)ss);
    return true;
}

static bool pt_parse_rule(const char **p_io, struct micros_tz_rule *out)
{
    const char *p = *p_io;
    struct micros_tz_rule r = {0};

    r.time = 2 * PT_SECS_PER_HOUR;
    if (*p == 'M' || *p == 'm') {
        int mon = 0;
        int week = 0;
        int wday = 0;

        ++p;
        if (!pt_parse_uint(&p, 2, &mon) || mon < 1 || mon > 12 || *p != '.') {
            return false;
        }
        ++p;
        if (!pt_parse_uint(&p, 1, &week) || week < 1 || week > 5 || *p != '.') {
            return false;
        }
        ++p;
        if (!pt_parse_uint(&p, 1, &wday) || wday < 0 || wday > 6) {
            return false;
        }
        r.kind = MICROS_TZ_RULE_MWD;
        r.month = mon;
        r.week = week;
        r.wday = wday;
    } else if (*p == 'J' || *p == 'j') {
        int day = 0;

        ++p;
        if (!pt_parse_uint(&p, 3, &day) || day < 1 || day > 365) {
            return false;
        }
        r.kind = MICROS_TZ_RULE_JULIAN_NO_LEAP;
        r.day = day;
    } else if (pt_is_digit(*p)) {
        int day = 0;

        if (!pt_parse_uint(&p, 3, &day) || day < 0 || day > 365) {
            return false;
        }
        r.kind = MICROS_TZ_RULE_JULIAN_ZERO;
        r.day = day;
    } else {
        return false;
    }

    if (*p == '/') {
        ++p;
        if (!pt_parse_hms(&p, 167, &r.time)) {
            return false;
        }
    }
    *p_io = p;
    *out = r;
    return true;
}

void micros_tz_init_utc(struct micros_tz_state *out)
{
    if (out == NULL) {
        return;
    }
    *out = (struct micros_tz_state){0};
    pt_copy_str(out->std_name, sizeof(out->std_name), "UTC", 3U);
    out->dst_name[0] = '\0';
    out->std_offset = 0;
    out->dst_offset = 0;
    out->has_dst = false;
}

void micros_tz_parse(const char *tz_env, struct micros_tz_state *out)
{
    struct micros_tz_state parsed = {0};
    const char *p;

    if (out == NULL) {
        return;
    }
    micros_tz_init_utc(out);
    if (tz_env == NULL || tz_env[0] == '\0') {
        return;
    }
    p = tz_env;
    if (*p == ':') {
        ++p;
        if (
            (p[0] == 'U' && p[1] == 'T' && p[2] == 'C' && p[3] == '\0')
            || (p[0] == 'G' && p[1] == 'M' && p[2] == 'T' && p[3] == '\0')
        ) {
            pt_copy_str(out->std_name, sizeof(out->std_name), p, 3U);
        }
        return;
    }
    if (!pt_parse_tz_name(&p, parsed.std_name)) {
        return;
    }
    if (*p == '\0') {
        /* Bare zone name like "UTC" or "GMT" without offset: treat offset as 0. */
        parsed.std_offset = 0;
        *out = parsed;
        return;
    }
    if (!pt_parse_hms(&p, 24, &parsed.std_offset)) {
        return;
    }
    if (*p == '\0') {
        *out = parsed;
        return;
    }
    if (!pt_parse_tz_name(&p, parsed.dst_name)) {
        return;
    }
    parsed.has_dst = true;
    parsed.dst_offset = parsed.std_offset - PT_SECS_PER_HOUR;
    if (*p == '+' || *p == '-' || pt_is_digit(*p)) {
        if (!pt_parse_hms(&p, 24, &parsed.dst_offset)) {
            return;
        }
    }
    if (*p == '\0') {
        /* Default US rule when DST abbreviation is given without explicit transition rules. */
        parsed.start_rule = (struct micros_tz_rule){
            .kind = MICROS_TZ_RULE_MWD, .month = 3, .week = 2, .wday = 0, .time = 2 * PT_SECS_PER_HOUR,
        };
        parsed.end_rule = (struct micros_tz_rule){
            .kind = MICROS_TZ_RULE_MWD, .month = 11, .week = 1, .wday = 0, .time = 2 * PT_SECS_PER_HOUR,
        };
        *out = parsed;
        return;
    }
    if (*p != ',') {
        return;
    }
    ++p;
    if (!pt_parse_rule(&p, &parsed.start_rule) || *p != ',') {
        return;
    }
    ++p;
    if (!pt_parse_rule(&p, &parsed.end_rule) || *p != '\0') {
        return;
    }
    *out = parsed;
}

static int64_t pt_rule_day_of_year(int64_t year, const struct micros_tz_rule *rule)
{
    if (rule->kind == MICROS_TZ_RULE_JULIAN_NO_LEAP) {
        int yday = rule->day - 1;

        if (pt_is_leap_year(year) && rule->day >= 60) {
            ++yday;
        }
        return (int64_t)yday;
    }
    if (rule->kind == MICROS_TZ_RULE_JULIAN_ZERO) {
        return (int64_t)rule->day;
    }
    if (rule->kind == MICROS_TZ_RULE_MWD) {
        int64_t m1_days = pt_days_from_civil(year, rule->month, 1);
        int64_t y1_days = pt_days_from_civil(year, 1, 1);
        int m1_wday = pt_wday_from_days(m1_days);
        int delta = (rule->wday - m1_wday + 7) % 7;
        int day_in_month = 1 + delta + (rule->week - 1) * 7;
        int dim = pt_days_in_month(year, rule->month);

        while (day_in_month > dim) {
            day_in_month -= 7;
        }
        return (m1_days - y1_days) + (int64_t)(day_in_month - 1);
    }
    return 0;
}

static bool pt_rule_utc_sec(
    int64_t year,
    const struct micros_tz_rule *rule,
    int64_t active_offset_west,
    int64_t *utc_out
)
{
    int64_t y1_days = pt_days_from_civil(year, 1, 1);
    int64_t d = y1_days + pt_rule_day_of_year(year, rule);
    int64_t sec;

    if (!pt_mul_i64(d, PT_SECS_PER_DAY, &sec)) {
        return false;
    }
    if (!pt_add_i64(sec, rule->time, &sec)) {
        return false;
    }
    if (!pt_add_i64(sec, active_offset_west, &sec)) {
        return false;
    }
    *utc_out = sec;
    return true;
}

bool micros_tz_eval(
    const struct micros_tz_state *tz,
    int64_t utc_sec,
    int64_t *offset_west_out,
    const char **zone_out
)
{
    struct micros_tz_state utc_fallback;
    int64_t approx_local;
    int64_t approx_days;
    int64_t year;
    int mon;
    int mday;
    int yday;
    int64_t s_cur = 0;
    int64_t e_cur = 0;
    bool is_dst = false;

    if (tz == NULL) {
        micros_tz_init_utc(&utc_fallback);
        tz = &utc_fallback;
    }
    if (!tz->has_dst) {
        if (offset_west_out != NULL) {
            *offset_west_out = tz->std_offset;
        }
        if (zone_out != NULL) {
            *zone_out = tz->std_name;
        }
        return false;
    }
    if (!pt_sub_i64(utc_sec, tz->std_offset, &approx_local)) {
        approx_local = utc_sec;
    }
    approx_days = pt_floor_div(approx_local, PT_SECS_PER_DAY);
    if (approx_days < -PT_MAX_ABS_DAYS || approx_days > PT_MAX_ABS_DAYS) {
        if (offset_west_out != NULL) {
            *offset_west_out = tz->std_offset;
        }
        if (zone_out != NULL) {
            *zone_out = tz->std_name;
        }
        return false;
    }
    pt_civil_from_days(approx_days, &year, &mon, &mday, &yday);
    if (
        pt_rule_utc_sec(year, &tz->start_rule, tz->std_offset, &s_cur)
        && pt_rule_utc_sec(year, &tz->end_rule, tz->dst_offset, &e_cur)
    ) {
        if (s_cur <= e_cur) {
            /* Northern hemisphere: DST window for year k is [start(k), end(k)). */
            for (int64_t k = year - 1; k <= year + 1; ++k) {
                int64_t sk = 0;
                int64_t ek = 0;

                if (
                    pt_rule_utc_sec(k, &tz->start_rule, tz->std_offset, &sk)
                    && pt_rule_utc_sec(k, &tz->end_rule, tz->dst_offset, &ek)
                    && utc_sec >= sk
                    && utc_sec < ek
                ) {
                    is_dst = true;
                    break;
                }
            }
        } else {
            /* Southern hemisphere: DST window spans [start(k), end(k + 1)). */
            for (int64_t k = year - 1; k <= year + 1; ++k) {
                int64_t sk = 0;
                int64_t ek_next = 0;

                if (
                    pt_rule_utc_sec(k, &tz->start_rule, tz->std_offset, &sk)
                    && pt_rule_utc_sec(k + 1, &tz->end_rule, tz->dst_offset, &ek_next)
                    && utc_sec >= sk
                    && utc_sec < ek_next
                ) {
                    is_dst = true;
                    break;
                }
            }
        }
    }
    if (offset_west_out != NULL) {
        *offset_west_out = is_dst ? tz->dst_offset : tz->std_offset;
    }
    if (zone_out != NULL) {
        *zone_out = is_dst ? tz->dst_name : tz->std_name;
    }
    return is_dst;
}

static int pt_decompose_shifted(
    int64_t shifted_sec,
    int isdst,
    long gmtoff,
    const char *zone,
    struct micros_tm *out
)
{
    int64_t days;
    int64_t rem;
    int64_t year;
    int mon;
    int mday;
    int yday;
    int64_t tm_year;

    if (out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    days = pt_floor_div(shifted_sec, PT_SECS_PER_DAY);
    if (days < -PT_MAX_ABS_DAYS || days > PT_MAX_ABS_DAYS) {
        return MICROS_POSIX_EOVERFLOW;
    }
    rem = shifted_sec % PT_SECS_PER_DAY;
    if (rem < 0) {
        rem += PT_SECS_PER_DAY;
    }
    pt_civil_from_days(days, &year, &mon, &mday, &yday);
    tm_year = year - 1900;
    if (tm_year < (int64_t)INT_MIN || tm_year > (int64_t)INT_MAX) {
        return MICROS_POSIX_EOVERFLOW;
    }
    out->tm_sec = (int)(rem % PT_SECS_PER_MIN);
    out->tm_min = (int)((rem / PT_SECS_PER_MIN) % 60);
    out->tm_hour = (int)(rem / PT_SECS_PER_HOUR);
    out->tm_mday = mday;
    out->tm_mon = mon - 1;
    out->tm_year = (int)tm_year;
    out->tm_wday = pt_wday_from_days(days);
    out->tm_yday = yday;
    out->tm_isdst = isdst;
    out->tm_gmtoff = gmtoff;
    out->tm_zone = zone;
    return 0;
}

int micros_time_gmtime(int64_t utc_sec, struct micros_tm *out)
{
    return pt_decompose_shifted(utc_sec, 0, 0L, "UTC", out);
}

int micros_time_localtime(
    int64_t utc_sec,
    const struct micros_tz_state *tz,
    struct micros_tm *out
)
{
    int64_t offset_west = 0;
    const char *zone = "UTC";
    bool is_dst;
    int64_t shifted;

    if (out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    is_dst = micros_tz_eval(tz, utc_sec, &offset_west, &zone);
    if (!pt_sub_i64(utc_sec, offset_west, &shifted)) {
        return MICROS_POSIX_EOVERFLOW;
    }
    return pt_decompose_shifted(shifted, is_dst ? 1 : 0, (long)(-offset_west), zone, out);
}

static int pt_tm_to_linear_sec(const struct micros_tm *tm, int64_t *sec_out)
{
    int64_t base_year;
    int64_t mon_carry;
    int norm_mon;
    int64_t year;
    int64_t days;
    int64_t day_sec;
    int64_t h_sec;
    int64_t m_sec;
    int64_t total;

    if (tm == NULL || sec_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    base_year = (int64_t)tm->tm_year + 1900;
    mon_carry = pt_floor_div((int64_t)tm->tm_mon, 12);
    norm_mon = (int)((int64_t)tm->tm_mon - mon_carry * 12) + 1;
    if (!pt_add_i64(base_year, mon_carry, &year)) {
        return MICROS_POSIX_EOVERFLOW;
    }
    /* Guard year before civil->days conversion. */
    if (year < -2200000000LL || year > 2200000000LL) {
        return MICROS_POSIX_EOVERFLOW;
    }
    days = pt_days_from_civil(year, norm_mon, 1);
    if (!pt_add_i64(days, (int64_t)tm->tm_mday - 1, &days)) {
        return MICROS_POSIX_EOVERFLOW;
    }
    if (!pt_mul_i64(days, PT_SECS_PER_DAY, &day_sec)) {
        return MICROS_POSIX_EOVERFLOW;
    }
    if (
        !pt_mul_i64((int64_t)tm->tm_hour, PT_SECS_PER_HOUR, &h_sec)
        || !pt_mul_i64((int64_t)tm->tm_min, PT_SECS_PER_MIN, &m_sec)
        || !pt_add_i64(day_sec, h_sec, &total)
        || !pt_add_i64(total, m_sec, &total)
        || !pt_add_i64(total, (int64_t)tm->tm_sec, &total)
    ) {
        return MICROS_POSIX_EOVERFLOW;
    }
    *sec_out = total;
    return 0;
}

int micros_time_timegm(struct micros_tm *tm, int64_t *utc_out)
{
    int64_t utc = 0;
    struct micros_tm norm;
    int rc;

    if (tm == NULL || utc_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    rc = pt_tm_to_linear_sec(tm, &utc);
    if (rc != 0) {
        return rc;
    }
    rc = micros_time_gmtime(utc, &norm);
    if (rc != 0) {
        return rc;
    }
    *tm = norm;
    *utc_out = utc;
    return 0;
}

int micros_time_mktime(
    struct micros_tm *tm,
    const struct micros_tz_state *tz,
    int64_t *utc_out
)
{
    struct micros_tz_state utc_fallback;
    int64_t local_sec = 0;
    int64_t utc = 0;
    struct micros_tm norm;
    int rc;

    if (tm == NULL || utc_out == NULL) {
        return MICROS_POSIX_EINVAL;
    }
    if (tz == NULL) {
        micros_tz_init_utc(&utc_fallback);
        tz = &utc_fallback;
    }
    rc = pt_tm_to_linear_sec(tm, &local_sec);
    if (rc != 0) {
        return rc;
    }
    if (!tz->has_dst) {
        if (!pt_add_i64(local_sec, tz->std_offset, &utc)) {
            return MICROS_POSIX_EOVERFLOW;
        }
    } else if (tm->tm_isdst > 0) {
        if (!pt_add_i64(local_sec, tz->dst_offset, &utc)) {
            return MICROS_POSIX_EOVERFLOW;
        }
    } else if (tm->tm_isdst == 0) {
        if (!pt_add_i64(local_sec, tz->std_offset, &utc)) {
            return MICROS_POSIX_EOVERFLOW;
        }
    } else {
        int64_t cand_std = 0;
        int64_t cand_dst = 0;
        bool ok_std = pt_add_i64(local_sec, tz->std_offset, &cand_std);
        bool ok_dst = pt_add_i64(local_sec, tz->dst_offset, &cand_dst);

        if (!ok_std && !ok_dst) {
            return MICROS_POSIX_EOVERFLOW;
        }
        if (ok_std && !micros_tz_eval(tz, cand_std, NULL, NULL)) {
            utc = cand_std;
        } else if (ok_dst && micros_tz_eval(tz, cand_dst, NULL, NULL)) {
            utc = cand_dst;
        } else if (ok_std) {
            /* Spring-forward gap: normalize forward via standard offset. */
            utc = cand_std;
        } else {
            utc = cand_dst;
        }
    }
    rc = micros_time_localtime(utc, tz, &norm);
    if (rc != 0) {
        return rc;
    }
    *tm = norm;
    *utc_out = utc;
    return 0;
}

struct pt_buf {
    char *dst;
    size_t cap;
    size_t len;
    bool overflow;
};

static void pt_buf_putc(struct pt_buf *b, char c)
{
    if (b->overflow || b->cap == 0) {
        b->overflow = true;
        return;
    }
    if (b->len + 1U >= b->cap) {
        b->overflow = true;
        return;
    }
    b->dst[b->len++] = c;
}

static void pt_buf_puts(struct pt_buf *b, const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0') {
        pt_buf_putc(b, *s++);
    }
}

static void pt_buf_put_u64(struct pt_buf *b, uint64_t v, int min_width, char pad)
{
    char tmp[32];
    int n = 0;

    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < (int)sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10U));
            v /= 10U;
        }
    }
    while (n < min_width) {
        pt_buf_putc(b, pad);
        --min_width;
    }
    while (n > 0) {
        pt_buf_putc(b, tmp[--n]);
    }
}

static void pt_buf_put_i64(struct pt_buf *b, int64_t v, int min_width, char pad)
{
    uint64_t mag;

    if (v < 0) {
        pt_buf_putc(b, '-');
        mag = (uint64_t)(-(v + 1)) + 1U;
        if (min_width > 0) {
            --min_width;
        }
    } else {
        mag = (uint64_t)v;
    }
    pt_buf_put_u64(b, mag, min_width, pad);
}

static void pt_iso_week(const struct micros_tm *tm, int64_t *iso_year_out, int *iso_week_out)
{
    int64_t y = (int64_t)tm->tm_year + 1900;
    int iso_wday = tm->tm_wday == 0 ? 7 : tm->tm_wday;
    int thu_yday = tm->tm_yday + (4 - iso_wday);
    int year_days = pt_is_leap_year(y) ? 366 : 365;

    if (thu_yday < 0) {
        int prev_days = pt_is_leap_year(y - 1) ? 366 : 365;

        *iso_year_out = y - 1;
        *iso_week_out = (thu_yday + prev_days) / 7 + 1;
    } else if (thu_yday >= year_days) {
        *iso_year_out = y + 1;
        *iso_week_out = 1;
    } else {
        *iso_year_out = y;
        *iso_week_out = thu_yday / 7 + 1;
    }
}

static int pt_clamp_index(int v, int limit)
{
    if (v < 0 || v >= limit) {
        return 0;
    }
    return v;
}

static void pt_strftime_inner(
    struct pt_buf *b,
    const char *fmt,
    const struct micros_tm *tm,
    const struct micros_tz_state *tz,
    int depth
)
{
    if (depth > 2) {
        b->overflow = true;
        return;
    }
    for (const char *p = fmt; *p != '\0' && !b->overflow; ++p) {
        char spec;

        if (*p != '%') {
            pt_buf_putc(b, *p);
            continue;
        }
        ++p;
        if (*p == '\0') {
            pt_buf_putc(b, '%');
            break;
        }
        if (*p == 'E' || *p == 'O') {
            if (p[1] != '\0') {
                ++p;
            }
        }
        spec = *p;
        switch (spec) {
        case '%':
            pt_buf_putc(b, '%');
            break;
        case 'a':
            pt_buf_puts(b, pt_wday_abbr[pt_clamp_index(tm->tm_wday, 7)]);
            break;
        case 'A':
            pt_buf_puts(b, pt_wday_full[pt_clamp_index(tm->tm_wday, 7)]);
            break;
        case 'b':
        case 'h':
            pt_buf_puts(b, pt_mon_abbr[pt_clamp_index(tm->tm_mon, 12)]);
            break;
        case 'B':
            pt_buf_puts(b, pt_mon_full[pt_clamp_index(tm->tm_mon, 12)]);
            break;
        case 'c':
            pt_strftime_inner(b, "%a %b %e %H:%M:%S %Y", tm, tz, depth + 1);
            break;
        case 'C': {
            int64_t c = pt_floor_div((int64_t)tm->tm_year + 1900, 100);

            pt_buf_put_i64(b, c, 2, '0');
            break;
        }
        case 'd':
            pt_buf_put_i64(b, tm->tm_mday, 2, '0');
            break;
        case 'D':
            pt_strftime_inner(b, "%m/%d/%y", tm, tz, depth + 1);
            break;
        case 'e':
            pt_buf_put_i64(b, tm->tm_mday, 2, ' ');
            break;
        case 'F':
            pt_strftime_inner(b, "%Y-%m-%d", tm, tz, depth + 1);
            break;
        case 'g':
        case 'G':
        case 'V': {
            int64_t iy = 0;
            int iw = 1;

            pt_iso_week(tm, &iy, &iw);
            if (spec == 'V') {
                pt_buf_put_i64(b, iw, 2, '0');
            } else if (spec == 'G') {
                pt_buf_put_i64(b, iy, 4, '0');
            } else {
                int64_t g2 = ((iy % 100) + 100) % 100;

                pt_buf_put_i64(b, g2, 2, '0');
            }
            break;
        }
        case 'H':
            pt_buf_put_i64(b, tm->tm_hour, 2, '0');
            break;
        case 'I': {
            int h12 = tm->tm_hour % 12;

            if (h12 <= 0) {
                h12 += 12;
            }
            pt_buf_put_i64(b, h12, 2, '0');
            break;
        }
        case 'j':
            pt_buf_put_i64(b, (int64_t)tm->tm_yday + 1, 3, '0');
            break;
        case 'm':
            pt_buf_put_i64(b, (int64_t)tm->tm_mon + 1, 2, '0');
            break;
        case 'M':
            pt_buf_put_i64(b, tm->tm_min, 2, '0');
            break;
        case 'n':
            pt_buf_putc(b, '\n');
            break;
        case 'p':
            pt_buf_puts(b, tm->tm_hour < 12 ? "AM" : "PM");
            break;
        case 'r':
            pt_strftime_inner(b, "%I:%M:%S %p", tm, tz, depth + 1);
            break;
        case 'R':
            pt_strftime_inner(b, "%H:%M", tm, tz, depth + 1);
            break;
        case 's': {
            struct micros_tm copy = *tm;
            int64_t epoch = 0;

            if (micros_time_mktime(&copy, tz, &epoch) == 0) {
                pt_buf_put_i64(b, epoch, 1, '0');
            }
            break;
        }
        case 'S':
            pt_buf_put_i64(b, tm->tm_sec, 2, '0');
            break;
        case 't':
            pt_buf_putc(b, '\t');
            break;
        case 'T':
            pt_strftime_inner(b, "%H:%M:%S", tm, tz, depth + 1);
            break;
        case 'u':
            pt_buf_put_i64(b, tm->tm_wday == 0 ? 7 : tm->tm_wday, 1, '0');
            break;
        case 'U': {
            int w = (tm->tm_yday + 7 - pt_clamp_index(tm->tm_wday, 7)) / 7;

            pt_buf_put_i64(b, w < 0 ? 0 : w, 2, '0');
            break;
        }
        case 'w':
            pt_buf_put_i64(b, pt_clamp_index(tm->tm_wday, 7), 1, '0');
            break;
        case 'W': {
            int mon_wday = (pt_clamp_index(tm->tm_wday, 7) + 6) % 7;
            int w = (tm->tm_yday + 7 - mon_wday) / 7;

            pt_buf_put_i64(b, w < 0 ? 0 : w, 2, '0');
            break;
        }
        case 'x':
            pt_strftime_inner(b, "%m/%d/%y", tm, tz, depth + 1);
            break;
        case 'X':
            pt_strftime_inner(b, "%H:%M:%S", tm, tz, depth + 1);
            break;
        case 'y': {
            int64_t y2 = (((int64_t)tm->tm_year + 1900) % 100 + 100) % 100;

            pt_buf_put_i64(b, y2, 2, '0');
            break;
        }
        case 'Y': {
            int64_t y = (int64_t)tm->tm_year + 1900;

            if (y < 0) {
                pt_buf_putc(b, '-');
                pt_buf_put_u64(b, (uint64_t)(-(y + 1)) + 1U, 4, '0');
            } else {
                pt_buf_put_u64(b, (uint64_t)y, 4, '0');
            }
            break;
        }
        case 'z': {
            int64_t off_east;
            uint64_t mag;

            if (tm->tm_isdst < 0) {
                break;
            }
            if (tm->tm_zone != NULL) {
                off_east = (int64_t)tm->tm_gmtoff;
            } else if (tz != NULL) {
                off_east = (tm->tm_isdst > 0 && tz->has_dst) ? -tz->dst_offset : -tz->std_offset;
            } else {
                off_east = 0;
            }
            if (off_east < 0) {
                pt_buf_putc(b, '-');
                mag = (uint64_t)(-(off_east + 1)) + 1U;
            } else {
                pt_buf_putc(b, '+');
                mag = (uint64_t)off_east;
            }
            pt_buf_put_u64(b, mag / PT_SECS_PER_HOUR, 2, '0');
            pt_buf_put_u64(b, (mag % PT_SECS_PER_HOUR) / PT_SECS_PER_MIN, 2, '0');
            break;
        }
        case 'Z': {
            const char *zone = NULL;

            if (tm->tm_isdst < 0) {
                break;
            }
            if (tm->tm_zone != NULL) {
                zone = tm->tm_zone;
            } else if (tz != NULL) {
                zone = (tm->tm_isdst > 0 && tz->has_dst) ? tz->dst_name : tz->std_name;
            } else {
                zone = "UTC";
            }
            pt_buf_puts(b, zone);
            break;
        }
        default:
            pt_buf_putc(b, '%');
            pt_buf_putc(b, spec);
            break;
        }
    }
}

size_t micros_time_strftime(
    char *buf,
    size_t maxsize,
    const char *fmt,
    const struct micros_tm *tm,
    const struct micros_tz_state *tz
)
{
    struct pt_buf b = {.dst = buf, .cap = maxsize, .len = 0, .overflow = false};

    if (buf == NULL || maxsize == 0 || fmt == NULL || tm == NULL) {
        return 0;
    }
    pt_strftime_inner(&b, fmt, tm, tz, 0);
    if (b.overflow) {
        return 0;
    }
    b.dst[b.len] = '\0';
    return b.len;
}

int micros_time_asctime(const struct micros_tm *tm, char *buf, size_t buf_size)
{
    struct pt_buf b = {.dst = buf, .cap = buf_size, .len = 0, .overflow = false};
    int64_t y;

    if (tm == NULL || buf == NULL || buf_size < 26U) {
        return MICROS_POSIX_EINVAL;
    }
    if (tm->tm_wday < 0 || tm->tm_wday > 6 || tm->tm_mon < 0 || tm->tm_mon > 11) {
        return MICROS_POSIX_EINVAL;
    }
    y = (int64_t)tm->tm_year + 1900;
    if (y < -999 || y > 9999) {
        return MICROS_POSIX_EOVERFLOW;
    }
    pt_buf_puts(&b, pt_wday_abbr[tm->tm_wday]);
    pt_buf_putc(&b, ' ');
    pt_buf_puts(&b, pt_mon_abbr[tm->tm_mon]);
    pt_buf_putc(&b, ' ');
    pt_buf_put_i64(&b, tm->tm_mday, 2, ' ');
    pt_buf_putc(&b, ' ');
    pt_buf_put_i64(&b, tm->tm_hour, 2, '0');
    pt_buf_putc(&b, ':');
    pt_buf_put_i64(&b, tm->tm_min, 2, '0');
    pt_buf_putc(&b, ':');
    pt_buf_put_i64(&b, tm->tm_sec, 2, '0');
    pt_buf_putc(&b, ' ');
    if (y < 0) {
        pt_buf_putc(&b, '-');
        pt_buf_put_u64(&b, (uint64_t)(-y), 3, '0');
    } else {
        pt_buf_put_u64(&b, (uint64_t)y, 4, '0');
    }
    pt_buf_putc(&b, '\n');
    if (b.overflow) {
        return MICROS_POSIX_ERANGE;
    }
    b.dst[b.len] = '\0';
    return 0;
}
