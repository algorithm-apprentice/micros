#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct __micros_locale {
    bool utf8;
};

struct plc_thread_slot {
    uint64_t key;
    locale_t loc;
};

static struct __micros_locale plc_locale_c = {.utf8 = false};
static struct __micros_locale plc_locale_utf8 = {.utf8 = true};
static bool plc_global_utf8;
static struct plc_thread_slot *plc_thread_slots;

static char plc_c_name[] = "C";
static char plc_utf8_name[] = "C.UTF-8";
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

static uint64_t plc_thread_key(void)
{
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->thread_key_hook != NULL) {
        return micros_posix_pthread_hooks->thread_key_hook();
    }
    return 0;
}

static bool plc_parse_locale_name(int category, const char *locale, bool *utf8_out)
{
    const char *eff = locale;

    if (eff == NULL) {
        return false;
    }
    if (eff[0] == '\0') {
        static const char *const cat_envs[7] = {
            "LC_CTYPE", "LC_COLLATE", "LC_CTYPE", "LC_MONETARY",
            "LC_NUMERIC", "LC_TIME", "LC_MESSAGES",
        };
        const char *v = getenv("LC_ALL");

        if ((v == NULL || v[0] == '\0') && category >= LC_ALL && category <= LC_MESSAGES) {
            v = getenv(cat_envs[category]);
        }
        if (v == NULL || v[0] == '\0') {
            v = getenv("LANG");
        }
        eff = (v != NULL && v[0] != '\0') ? v : "C";
    }
    if (strcmp(eff, "C") == 0 || strcmp(eff, "POSIX") == 0) {
        *utf8_out = false;
        return true;
    }
    if (
        strcmp(eff, "C.UTF-8") == 0
        || strcmp(eff, "C.utf8") == 0
        || strcmp(eff, "POSIX.UTF-8") == 0
        || strcmp(eff, "POSIX.utf8") == 0
    ) {
        *utf8_out = true;
        return true;
    }
    return false;
}

bool micros_posix_locale_is_utf8(void)
{
    if (plc_thread_slots != NULL) {
        uint64_t key = plc_thread_key();
        size_t slot = (size_t)(key & 0xffU);

        if (slot < PTHREAD_THREADS_MAX && plc_thread_slots[slot].key == key
            && plc_thread_slots[slot].loc != NULL
            && plc_thread_slots[slot].loc != LC_GLOBAL_LOCALE) {
            return plc_thread_slots[slot].loc->utf8;
        }
    }
    return plc_global_utf8;
}

bool micros_posix_locale_obj_is_utf8(struct __micros_locale *loc)
{
    if (loc == &plc_locale_utf8) {
        return true;
    }
    if (loc == &plc_locale_c) {
        return false;
    }
    return plc_global_utf8;
}

size_t __micros_mb_cur_max(void)
{
    return micros_posix_locale_is_utf8() ? 4U : 1U;
}

char *setlocale(int category, const char *locale)
{
    bool utf8 = false;

    if (category < LC_ALL || category > LC_MESSAGES) {
        return NULL;
    }
    if (locale == NULL) {
        return plc_global_utf8 ? plc_utf8_name : plc_c_name;
    }
    if (!plc_parse_locale_name(category, locale, &utf8)) {
        return NULL;
    }
    if (category == LC_ALL || category == LC_CTYPE) {
        plc_global_utf8 = utf8;
    }
    return utf8 ? plc_utf8_name : plc_c_name;
}

struct lconv *localeconv(void)
{
    return &plc_c_lconv;
}

locale_t newlocale(int category_mask, const char *locale, locale_t base)
{
    bool utf8 = false;

    if ((category_mask & ~LC_ALL_MASK) != 0 || locale == NULL) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (base != (locale_t)0 && base != &plc_locale_c && base != &plc_locale_utf8) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (category_mask == 0) {
        return base != (locale_t)0 ? base : &plc_locale_c;
    }
    {
        static const struct {
            int mask;
            int cat;
        } cats[] = {
            {LC_COLLATE_MASK, LC_COLLATE},
            {LC_CTYPE_MASK, LC_CTYPE},
            {LC_MONETARY_MASK, LC_MONETARY},
            {LC_NUMERIC_MASK, LC_NUMERIC},
            {LC_TIME_MASK, LC_TIME},
            {LC_MESSAGES_MASK, LC_MESSAGES},
        };
        bool ctype_utf8 = (base == &plc_locale_utf8);

        for (size_t i = 0; i < sizeof(cats) / sizeof(cats[0]); ++i) {
            if ((category_mask & cats[i].mask) == 0) {
                continue;
            }
            if (!plc_parse_locale_name(cats[i].cat, locale, &utf8)) {
                errno = ENOENT;
                return (locale_t)0;
            }
            if (cats[i].cat == LC_CTYPE) {
                ctype_utf8 = utf8;
            }
        }
        return ctype_utf8 ? &plc_locale_utf8 : &plc_locale_c;
    }
}

locale_t duplocale(locale_t locobj)
{
    if (locobj == NULL) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (locobj == LC_GLOBAL_LOCALE) {
        return plc_global_utf8 ? &plc_locale_utf8 : &plc_locale_c;
    }
    if (locobj != &plc_locale_c && locobj != &plc_locale_utf8) {
        errno = EINVAL;
        return (locale_t)0;
    }
    return locobj;
}

void freelocale(locale_t locobj)
{
    (void)locobj;
}

locale_t uselocale(locale_t newloc)
{
    uint64_t key = plc_thread_key();
    size_t slot = (size_t)(key & 0xffU);
    locale_t prev = LC_GLOBAL_LOCALE;

    if (slot >= PTHREAD_THREADS_MAX) {
        slot = 0;
    }
    if (plc_thread_slots != NULL && plc_thread_slots[slot].key == key
        && plc_thread_slots[slot].loc != NULL) {
        prev = plc_thread_slots[slot].loc;
    }
    if (newloc == (locale_t)0) {
        return prev;
    }
    if (newloc != LC_GLOBAL_LOCALE && newloc != &plc_locale_c && newloc != &plc_locale_utf8) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (plc_thread_slots == NULL) {
        plc_thread_slots = (struct plc_thread_slot *)calloc(
            PTHREAD_THREADS_MAX, sizeof(*plc_thread_slots)
        );
        if (plc_thread_slots == NULL) {
            errno = ENOMEM;
            return (locale_t)0;
        }
    }
    plc_thread_slots[slot].key = key;
    plc_thread_slots[slot].loc = newloc;
    return prev;
}

static char *plc_langinfo_impl(nl_item item, bool utf8)
{
    static const char *const days[7] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
    };
    static const char *const abdays[7] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat",
    };
    static const char *const mons[12] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December",
    };
    static const char *const abmons[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };

    if (item >= DAY_1 && item <= DAY_7) {
        return (char *)days[item - DAY_1];
    }
    if (item >= ABDAY_1 && item <= ABDAY_7) {
        return (char *)abdays[item - ABDAY_1];
    }
    if (item >= MON_1 && item <= MON_12) {
        return (char *)mons[item - MON_1];
    }
    if (item >= ABMON_1 && item <= ABMON_12) {
        return (char *)abmons[item - ABMON_1];
    }
    switch (item) {
    case CODESET:
        return (char *)(utf8 ? "UTF-8" : "US-ASCII");
    case D_T_FMT:
        return (char *)"%a %b %e %H:%M:%S %Y";
    case D_FMT:
        return (char *)"%m/%d/%y";
    case T_FMT:
        return (char *)"%H:%M:%S";
    case T_FMT_AMPM:
        return (char *)"%I:%M:%S %p";
    case AM_STR:
        return (char *)"AM";
    case PM_STR:
        return (char *)"PM";
    case RADIXCHAR:
        return plc_dot;
    case THOUSEP:
    case CRNCYSTR:
        return plc_empty;
    case YESEXPR:
        return (char *)"^[yY]";
    case NOEXPR:
        return (char *)"^[nN]";
    default:
        return plc_empty;
    }
}

char *nl_langinfo(nl_item item)
{
    return plc_langinfo_impl(item, micros_posix_locale_is_utf8());
}

char *nl_langinfo_l(nl_item item, locale_t locale)
{
    return plc_langinfo_impl(item, micros_posix_locale_obj_is_utf8(locale));
}
