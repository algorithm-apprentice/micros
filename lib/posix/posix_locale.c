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
    uint8_t mask;
};

struct plc_thread_slot {
    uint64_t key;
    locale_t loc;
};

enum {
    PLC_ALL_CAT_BITS = 0x3fU, /* bits 0..5 -> LC_COLLATE(1)..LC_MESSAGES(6) */
};

static struct __micros_locale plc_locales[64];
static uint8_t plc_global_mask;
static struct plc_thread_slot *plc_thread_slots;

static char plc_c_name[] = "C";
static char plc_utf8_name[] = "C.UTF-8";
static char plc_mixed_name[10];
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

static inline uint64_t plc_thread_key(void)
{
    if (plibc_pthread_hooks != NULL && plibc_pthread_hooks->thread_key_hook != NULL) {
        return plibc_pthread_hooks->thread_key_hook();
    }
    return 0;
}

static bool plc_parse_locale_name(int category, const char *locale, bool *utf8_out)
{
    const char *eff = locale;
    const char *rest;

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
    if (eff[0] == 'C') {
        rest = eff + 1;
    } else if (strncmp(eff, "POSIX", 5) == 0) {
        rest = eff + 5;
    } else {
        return false;
    }
    if (rest[0] == '\0') {
        *utf8_out = false;
        return true;
    }
    if (strcmp(rest, ".UTF-8") == 0 || strcmp(rest, ".utf8") == 0) {
        *utf8_out = true;
        return true;
    }
    return false;
}

static bool plc_valid_obj(const struct __micros_locale *loc)
{
    return loc >= plc_locales && loc < plc_locales + 64;
}

static locale_t plc_loc_for_mask(uint8_t mask)
{
    mask &= PLC_ALL_CAT_BITS;
    plc_locales[mask].mask = mask;
    return &plc_locales[mask];
}

static uint8_t plc_cat_bit(int category)
{
    return (uint8_t)(1U << (unsigned int)(category - LC_COLLATE));
}

uint8_t plibc_locale_mask(void)
{
    struct plc_thread_slot *slots = __atomic_load_n(&plc_thread_slots, __ATOMIC_ACQUIRE);

    if (slots != NULL) {
        const struct plibc_pthread_hooks *h = plibc_pthread_hooks;
        uint64_t key = (h != NULL && h->thread_key_hook != NULL) ? h->thread_key_hook() : 0ULL;
        struct plc_thread_slot *s = &slots[key & 63U];

        if (s->key == key && s->loc != NULL && s->loc != LC_GLOBAL_LOCALE) {
            return s->loc->mask;
        }
    }
    return plc_global_mask;
}

uint8_t plibc_locale_obj_mask(struct __micros_locale *loc)
{
    if (loc == LC_C_LOCALE) {
        return 0U;
    }
    return plc_valid_obj(loc) ? loc->mask : plc_global_mask;
}

size_t __micros_mb_cur_max(void)
{
    return plibc_locale_is_utf8() ? 4U : 1U;
}

static char *plc_format_all(uint8_t mask)
{
    if (mask == 0U) {
        return plc_c_name;
    }
    if (mask == PLC_ALL_CAT_BITS) {
        return plc_utf8_name;
    }
    plc_mixed_name[0] = 'C';
    plc_mixed_name[1] = ':';
    for (unsigned int i = 0; i < 6U; ++i) {
        plc_mixed_name[2U + i] = ((mask >> i) & 1U) != 0U ? '1' : '0';
    }
    plc_mixed_name[8] = '\0';
    return plc_mixed_name;
}

char *setlocale(int category, const char *locale)
{
    bool utf8 = false;

    if (category < LC_ALL || category > LC_MESSAGES) {
        return NULL;
    }
    if (locale == NULL) {
        if (category == LC_ALL) {
            return plc_format_all(plc_global_mask);
        }
        return (plc_global_mask & plc_cat_bit(category)) != 0U ? plc_utf8_name : plc_c_name;
    }
    if (category == LC_ALL) {
        uint8_t new_mask = 0U;

        if (locale[0] == 'C' && locale[1] == ':' && strlen(locale) == 8U) {
            for (unsigned int i = 0; i < 6U; ++i) {
                char ch = locale[2U + i];

                if (ch != '0' && ch != '1') {
                    return NULL;
                }
                if (ch == '1') {
                    new_mask |= (uint8_t)(1U << i);
                }
            }
        } else {
            for (int cat = LC_COLLATE; cat <= LC_MESSAGES; ++cat) {
                if (!plc_parse_locale_name(cat, locale, &utf8)) {
                    return NULL;
                }
                if (utf8) {
                    new_mask |= plc_cat_bit(cat);
                }
            }
        }
        plc_global_mask = new_mask;
        return plc_format_all(plc_global_mask);
    }
    if (!plc_parse_locale_name(category, locale, &utf8)) {
        return NULL;
    }
    if (utf8) {
        plc_global_mask |= plc_cat_bit(category);
    } else {
        plc_global_mask &= (uint8_t)~plc_cat_bit(category);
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
    uint8_t mask = 0U;

    if ((category_mask & ~LC_ALL_MASK) != 0 || locale == NULL) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (base == LC_C_LOCALE) {
        mask = 0U;
    } else if (base != (locale_t)0) {
        if (!plc_valid_obj(base)) {
            errno = EINVAL;
            return (locale_t)0;
        }
        mask = (uint8_t)(base - plc_locales);
    }
    if (category_mask == 0) {
        return plc_loc_for_mask(mask);
    }
    for (int cat = LC_COLLATE; cat <= LC_MESSAGES; ++cat) {
        uint8_t bit = plc_cat_bit(cat);

        if ((category_mask & (int)bit) == 0) {
            continue;
        }
        if (!plc_parse_locale_name(cat, locale, &utf8)) {
            errno = ENOENT;
            return (locale_t)0;
        }
        if (utf8) {
            mask |= bit;
        } else {
            mask &= (uint8_t)~bit;
        }
    }
    return plc_loc_for_mask(mask);
}

locale_t duplocale(locale_t locobj)
{
    if (locobj == NULL) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (locobj == LC_GLOBAL_LOCALE) {
        return plc_loc_for_mask(plc_global_mask);
    }
    if (locobj == LC_C_LOCALE) {
        return plc_loc_for_mask(0U);
    }
    if (!plc_valid_obj(locobj)) {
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
    size_t slot = (size_t)(key & 63U);
    locale_t prev = LC_GLOBAL_LOCALE;

    struct plc_thread_slot *slots = __atomic_load_n(&plc_thread_slots, __ATOMIC_ACQUIRE);

    if (slots != NULL && slots[slot].key == key && slots[slot].loc != NULL) {
        prev = slots[slot].loc;
    }
    if (newloc == (locale_t)0) {
        return prev;
    }
    if (newloc == LC_C_LOCALE) {
        newloc = plc_loc_for_mask(0U);
    }
    if (newloc != LC_GLOBAL_LOCALE && !plc_valid_obj(newloc)) {
        errno = EINVAL;
        return (locale_t)0;
    }
    if (slots == NULL) {
        struct plc_thread_slot *fresh = (struct plc_thread_slot *)calloc(
            PTHREAD_THREADS_MAX, sizeof(*fresh)
        );
        struct plc_thread_slot *expected = NULL;

        if (fresh == NULL) {
            errno = ENOMEM;
            return (locale_t)0;
        }
        if (!__atomic_compare_exchange_n(
                &plc_thread_slots, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE
            )) {
            free(fresh);
            slots = expected;
        } else {
            slots = fresh;
        }
    }
    slots[slot].key = key;
    slots[slot].loc = newloc;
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
    return plc_langinfo_impl(item, plibc_locale_is_utf8());
}

char *nl_langinfo_l(nl_item item, locale_t locale)
{
    return plc_langinfo_impl(item, plibc_locale_obj_is_utf8(locale));
}
