#ifndef _MICROS_POSIX_LIBINTL_H
#define _MICROS_POSIX_LIBINTL_H

#ifndef _MICROS_LOCALE_T_DEFINED
#define _MICROS_LOCALE_T_DEFINED
typedef struct __micros_locale *locale_t;
#endif

char *gettext(const char *msgid);
char *dgettext(const char *domainname, const char *msgid);
char *dcgettext(const char *domainname, const char *msgid, int category);
char *ngettext(const char *msgid1, const char *msgid2, unsigned long int n);
char *dngettext(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n
);
char *dcngettext(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    int category
);

char *gettext_l(const char *msgid, locale_t locale);
char *dgettext_l(const char *domainname, const char *msgid, locale_t locale);
char *dcgettext_l(
    const char *domainname,
    const char *msgid,
    int category,
    locale_t locale
);
char *ngettext_l(
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    locale_t locale
);
char *dngettext_l(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    locale_t locale
);
char *dcngettext_l(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    int category,
    locale_t locale
);

char *textdomain(const char *domainname);
char *bindtextdomain(const char *domainname, const char *dirname);
char *bind_textdomain_codeset(const char *domainname, const char *codeset);

#endif
