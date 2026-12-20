#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_wchar_core.h"

#include <wctype.h>

int iswalnum(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_ALNUM, plibc_locale_is_utf8());
}

int iswalpha(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_ALPHA, plibc_locale_is_utf8());
}

int iswblank(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_BLANK, plibc_locale_is_utf8());
}

int iswcntrl(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_CNTRL, plibc_locale_is_utf8());
}

int iswdigit(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_DIGIT, plibc_locale_is_utf8());
}

int iswgraph(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_GRAPH, plibc_locale_is_utf8());
}

int iswlower(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_LOWER, plibc_locale_is_utf8());
}

int iswprint(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_PRINT, plibc_locale_is_utf8());
}

int iswpunct(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_PUNCT, plibc_locale_is_utf8());
}

int iswspace(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_SPACE, plibc_locale_is_utf8());
}

int iswupper(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_UPPER, plibc_locale_is_utf8());
}

int iswxdigit(wint_t wc)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_XDIGIT, plibc_locale_is_utf8());
}

wint_t towlower(wint_t wc)
{
    return (wint_t)plibc_towctrans_core(
        (uint32_t)wc, PLIBC_WCTRANS_TOLOWER, plibc_locale_is_utf8()
    );
}

wint_t towupper(wint_t wc)
{
    return (wint_t)plibc_towctrans_core(
        (uint32_t)wc, PLIBC_WCTRANS_TOUPPER, plibc_locale_is_utf8()
    );
}

wctype_t wctype(const char *property)
{
    return plibc_wctype_lookup_core(property);
}

int iswctype(wint_t wc, wctype_t charclass)
{
    return plibc_iswctype_core((uint32_t)wc, charclass, plibc_locale_is_utf8());
}

wctrans_t wctrans(const char *charclass)
{
    return plibc_wctrans_lookup_core(charclass);
}

wint_t towctrans(wint_t wc, wctrans_t desc)
{
    return (wint_t)plibc_towctrans_core((uint32_t)wc, desc, plibc_locale_is_utf8());
}

int iswalnum_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_ALNUM, plibc_locale_obj_is_utf8(locale));
}

int iswalpha_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_ALPHA, plibc_locale_obj_is_utf8(locale));
}

int iswblank_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_BLANK, plibc_locale_obj_is_utf8(locale));
}

int iswcntrl_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_CNTRL, plibc_locale_obj_is_utf8(locale));
}

int iswdigit_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_DIGIT, plibc_locale_obj_is_utf8(locale));
}

int iswgraph_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_GRAPH, plibc_locale_obj_is_utf8(locale));
}

int iswlower_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_LOWER, plibc_locale_obj_is_utf8(locale));
}

int iswprint_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_PRINT, plibc_locale_obj_is_utf8(locale));
}

int iswpunct_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_PUNCT, plibc_locale_obj_is_utf8(locale));
}

int iswspace_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_SPACE, plibc_locale_obj_is_utf8(locale));
}

int iswupper_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_UPPER, plibc_locale_obj_is_utf8(locale));
}

int iswxdigit_l(wint_t wc, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, PLIBC_WCTYPE_XDIGIT, plibc_locale_obj_is_utf8(locale));
}

wint_t towlower_l(wint_t wc, locale_t locale)
{
    return (wint_t)plibc_towctrans_core(
        (uint32_t)wc, PLIBC_WCTRANS_TOLOWER, plibc_locale_obj_is_utf8(locale)
    );
}

wint_t towupper_l(wint_t wc, locale_t locale)
{
    return (wint_t)plibc_towctrans_core(
        (uint32_t)wc, PLIBC_WCTRANS_TOUPPER, plibc_locale_obj_is_utf8(locale)
    );
}

wctype_t wctype_l(const char *property, locale_t locale)
{
    (void)locale;
    return plibc_wctype_lookup_core(property);
}

int iswctype_l(wint_t wc, wctype_t charclass, locale_t locale)
{
    return plibc_iswctype_core((uint32_t)wc, charclass, plibc_locale_obj_is_utf8(locale));
}

wctrans_t wctrans_l(const char *charclass, locale_t locale)
{
    (void)locale;
    return plibc_wctrans_lookup_core(charclass);
}

wint_t towctrans_l(wint_t wc, wctrans_t desc, locale_t locale)
{
    return (wint_t)plibc_towctrans_core((uint32_t)wc, desc, plibc_locale_obj_is_utf8(locale));
}
