#include <limits.h>
#include <locale.h>
#include <stddef.h>
#include <string.h>

static char plc_c_name[] = "C";
static char plc_dot[] = ".";
static char plc_empty[] = "";

static struct lconv plc_c_lconv = {
    .decimal_point = plc_dot,
    .thousands_sep = plc_empty,
    .grouping = plc_empty,
    .int_curr_symbol = plc_empty,
    .currency_symbol = plc_empty,
    .mon_decimal_point = plc_empty,
    .mon_thousands_sep = plc_empty,
    .mon_grouping = plc_empty,
    .positive_sign = plc_empty,
    .negative_sign = plc_empty,
    .int_frac_digits = CHAR_MAX,
    .frac_digits = CHAR_MAX,
    .p_cs_precedes = CHAR_MAX,
    .p_sep_by_space = CHAR_MAX,
    .n_cs_precedes = CHAR_MAX,
    .n_sep_by_space = CHAR_MAX,
    .p_sign_posn = CHAR_MAX,
    .n_sign_posn = CHAR_MAX,
    .int_p_cs_precedes = CHAR_MAX,
    .int_p_sep_by_space = CHAR_MAX,
    .int_n_cs_precedes = CHAR_MAX,
    .int_n_sep_by_space = CHAR_MAX,
    .int_p_sign_posn = CHAR_MAX,
    .int_n_sign_posn = CHAR_MAX,
};

char *setlocale(int category, const char *locale)
{
    if (category < LC_ALL || category > LC_MESSAGES) {
        return NULL;
    }
    if (locale == NULL) {
        return plc_c_name;
    }
    if (
        strcmp(locale, "C") == 0
        || strcmp(locale, "POSIX") == 0
        || strcmp(locale, "") == 0
    ) {
        return plc_c_name;
    }
    return NULL;
}

struct lconv *localeconv(void)
{
    return &plc_c_lconv;
}
