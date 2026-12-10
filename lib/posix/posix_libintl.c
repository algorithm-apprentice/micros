#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_libintl_core.h"

#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    LI_MAX_MO_BYTES = 65536,
};

struct li_binding {
    char *domain;
    char *dirname;
    char *codeset;
};

struct li_cache_entry {
    char *path;
    struct micros_mo_db *db;
};

static char *li_cur_domain;
static char li_default_domain[] = "messages";
static char li_default_dir[] = "/usr/share/locale";
static struct li_binding *li_bindings;
static size_t li_binding_count;
static size_t li_binding_cap;
static struct li_cache_entry *li_cache;
static size_t li_cache_count;
static size_t li_cache_cap;

static char *li_dup_str(const char *s)
{
    size_t n = strlen(s);
    char *copy = (char *)malloc(n + 1U);

    if (copy != NULL) {
        memcpy(copy, s, n + 1U);
    }
    return copy;
}

static struct li_binding *li_find_binding(const char *domain, bool create)
{
    for (size_t i = 0; i < li_binding_count; ++i) {
        if (strcmp(li_bindings[i].domain, domain) == 0) {
            return &li_bindings[i];
        }
    }
    if (!create) {
        return NULL;
    }
    if (li_binding_count == li_binding_cap) {
        size_t ncap = li_binding_cap == 0 ? 8U : li_binding_cap * 2U;
        struct li_binding *nb = (struct li_binding *)realloc(li_bindings, ncap * sizeof(*nb));

        if (nb == NULL) {
            return NULL;
        }
        li_bindings = nb;
        li_binding_cap = ncap;
    }
    {
        char *dom_copy = li_dup_str(domain);

        if (dom_copy == NULL) {
            return NULL;
        }
        li_bindings[li_binding_count].domain = dom_copy;
        li_bindings[li_binding_count].dirname = NULL;
        li_bindings[li_binding_count].codeset = NULL;
        return &li_bindings[li_binding_count++];
    }
}

static void li_cache_invalidate_all(void)
{
    for (size_t i = 0; i < li_cache_count; ++i) {
        free(li_cache[i].path);
        micros_mo_free(li_cache[i].db);
    }
    li_cache_count = 0;
}

char *textdomain(const char *domainname)
{
    if (domainname == NULL) {
        return li_cur_domain != NULL ? li_cur_domain : li_default_domain;
    }
    if (domainname[0] == '\0') {
        free(li_cur_domain);
        li_cur_domain = NULL;
        return li_default_domain;
    }
    {
        char *copy = li_dup_str(domainname);

        if (copy == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        free(li_cur_domain);
        li_cur_domain = copy;
        return li_cur_domain;
    }
}

char *bindtextdomain(const char *domainname, const char *dirname)
{
    struct li_binding *b;

    if (domainname == NULL || domainname[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }
    if (dirname == NULL) {
        b = li_find_binding(domainname, false);
        return (b != NULL && b->dirname != NULL) ? b->dirname : li_default_dir;
    }
    b = li_find_binding(domainname, true);
    if (b == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    {
        char *copy = li_dup_str(dirname);

        if (copy == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        free(b->dirname);
        b->dirname = copy;
        li_cache_invalidate_all();
        return b->dirname;
    }
}

char *bind_textdomain_codeset(const char *domainname, const char *codeset)
{
    struct li_binding *b;

    if (domainname == NULL || domainname[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }
    if (codeset == NULL) {
        b = li_find_binding(domainname, false);
        return b != NULL ? b->codeset : NULL;
    }
    b = li_find_binding(domainname, true);
    if (b == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    {
        char *copy = li_dup_str(codeset);

        if (copy == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        free(b->codeset);
        b->codeset = copy;
        return b->codeset;
    }
}

static const char *li_category_name(int category)
{
    switch (category) {
    case LC_COLLATE: return "LC_COLLATE";
    case LC_CTYPE: return "LC_CTYPE";
    case LC_MONETARY: return "LC_MONETARY";
    case LC_NUMERIC: return "LC_NUMERIC";
    case LC_TIME: return "LC_TIME";
    case LC_MESSAGES: return "LC_MESSAGES";
    default: return NULL;
    }
}

static const struct micros_mo_db *li_cache_find(const char *path)
{
    for (size_t i = 0; i < li_cache_count; ++i) {
        if (strcmp(li_cache[i].path, path) == 0) {
            return li_cache[i].db;
        }
    }
    return NULL;
}

static const struct micros_mo_db *li_load_mo(const char *path)
{
    const struct micros_mo_db *existing = li_cache_find(path);
    int fd;
    uint8_t *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    struct micros_mo_db *db;
    char *path_copy;

    if (existing != NULL) {
        return existing;
    }

    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    for (;;) {
        uint8_t chunk[128];
        ssize_t nr = read(fd, chunk, sizeof(chunk));

        if (nr < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            (void)close(fd);
            return NULL;
        }
        if (nr == 0) {
            break;
        }
        if (len + (size_t)nr > LI_MAX_MO_BYTES) {
            free(buf);
            (void)close(fd);
            return NULL;
        }
        if (len + (size_t)nr > cap) {
            size_t ncap = cap == 0 ? 512U : cap * 2U;
            uint8_t *nb;

            while (ncap < len + (size_t)nr) {
                ncap *= 2U;
            }
            nb = (uint8_t *)realloc(buf, ncap);
            if (nb == NULL) {
                free(buf);
                (void)close(fd);
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        memcpy(buf + len, chunk, (size_t)nr);
        len += (size_t)nr;
    }
    (void)close(fd);

    db = micros_mo_parse(buf, len);
    free(buf);
    if (db == NULL) {
        return NULL;
    }
    /* Re-check after blocking I/O in case another thread cached the same path. */
    existing = li_cache_find(path);
    if (existing != NULL) {
        micros_mo_free(db);
        return existing;
    }
    if (li_cache_count == li_cache_cap) {
        size_t ncap = li_cache_cap == 0 ? 8U : li_cache_cap * 2U;
        struct li_cache_entry *nc = (struct li_cache_entry *)realloc(
            li_cache, ncap * sizeof(*nc)
        );

        if (nc == NULL) {
            micros_mo_free(db);
            return NULL;
        }
        li_cache = nc;
        li_cache_cap = ncap;
    }
    path_copy = li_dup_str(path);
    if (path_copy == NULL) {
        micros_mo_free(db);
        return NULL;
    }
    li_cache[li_cache_count].path = path_copy;
    li_cache[li_cache_count].db = db;
    ++li_cache_count;
    return db;
}

static const struct micros_mo_db *li_resolve_db(
    const char *domainname,
    int category,
    bool has_locale_arg,
    locale_t locale
)
{
    const char *dom = (domainname != NULL && domainname[0] != '\0')
        ? domainname
        : (li_cur_domain != NULL ? li_cur_domain : li_default_domain);
    const char *cat = li_category_name(category);
    const char *dir;
    struct li_binding *b;
    bool is_utf8;
    char path[PATH_MAX];
    int n;

    if (cat == NULL || strchr(dom, '/') != NULL) {
        return NULL;
    }
    if (has_locale_arg) {
        if (locale == (locale_t)0) {
            return NULL;
        }
        is_utf8 = (locale == LC_GLOBAL_LOCALE)
            ? micros_posix_locale_category_is_utf8(category)
            : micros_posix_locale_obj_category_is_utf8(locale, category);
    } else {
        is_utf8 = micros_posix_locale_category_is_utf8(category);
    }
    /* Per POSIX.1-2024: "C"/"POSIX" locale does not translate messages. */
    if (!is_utf8) {
        return NULL;
    }
    b = li_find_binding(dom, false);
    dir = (b != NULL && b->dirname != NULL) ? b->dirname : li_default_dir;
    n = snprintf(path, sizeof(path), "%s/C.UTF-8/%s/%s.mo", dir, cat, dom);
    if (n > 0 && (size_t)n < sizeof(path)) {
        const struct micros_mo_db *db = li_load_mo(path);

        if (db != NULL) {
            return db;
        }
    }
    n = snprintf(path, sizeof(path), "%s/C.utf8/%s/%s.mo", dir, cat, dom);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return NULL;
    }
    return li_load_mo(path);
}

static char *li_dcgettext_impl(
    const char *domainname,
    const char *msgid,
    int category,
    bool has_locale_arg,
    locale_t locale
)
{
    int saved_errno = errno;
    const struct micros_mo_db *db;
    const char *found;

    if (msgid == NULL) {
        return NULL;
    }
    if (msgid[0] == '\0') {
        return (char *)msgid;
    }
    db = li_resolve_db(domainname, category, has_locale_arg, locale);
    found = db != NULL ? micros_mo_lookup(db, msgid, strlen(msgid), NULL) : NULL;
    errno = saved_errno;
    return (char *)(found != NULL ? found : msgid);
}

static char *li_dcngettext_impl(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    int category,
    bool has_locale_arg,
    locale_t locale
)
{
    int saved_errno = errno;
    const struct micros_mo_db *db;
    const char *found;
    const char *fallback = (n == 1UL) ? msgid1 : msgid2;

    if (msgid1 == NULL || msgid2 == NULL) {
        return (char *)fallback;
    }
    db = li_resolve_db(domainname, category, has_locale_arg, locale);
    found = db != NULL ? micros_mo_lookup_plural(db, msgid1, msgid2, n) : NULL;
    errno = saved_errno;
    return (char *)(found != NULL ? found : fallback);
}

char *gettext(const char *msgid)
{
    return li_dcgettext_impl(NULL, msgid, LC_MESSAGES, false, (locale_t)0);
}

char *dgettext(const char *domainname, const char *msgid)
{
    return li_dcgettext_impl(domainname, msgid, LC_MESSAGES, false, (locale_t)0);
}

char *dcgettext(const char *domainname, const char *msgid, int category)
{
    return li_dcgettext_impl(domainname, msgid, category, false, (locale_t)0);
}

char *ngettext(const char *msgid1, const char *msgid2, unsigned long int n)
{
    return li_dcngettext_impl(NULL, msgid1, msgid2, n, LC_MESSAGES, false, (locale_t)0);
}

char *dngettext(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n
)
{
    return li_dcngettext_impl(domainname, msgid1, msgid2, n, LC_MESSAGES, false, (locale_t)0);
}

char *dcngettext(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    int category
)
{
    return li_dcngettext_impl(domainname, msgid1, msgid2, n, category, false, (locale_t)0);
}

char *gettext_l(const char *msgid, locale_t locale)
{
    return li_dcgettext_impl(NULL, msgid, LC_MESSAGES, true, locale);
}

char *dgettext_l(const char *domainname, const char *msgid, locale_t locale)
{
    return li_dcgettext_impl(domainname, msgid, LC_MESSAGES, true, locale);
}

char *dcgettext_l(
    const char *domainname,
    const char *msgid,
    int category,
    locale_t locale
)
{
    return li_dcgettext_impl(domainname, msgid, category, true, locale);
}

char *ngettext_l(
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    locale_t locale
)
{
    return li_dcngettext_impl(NULL, msgid1, msgid2, n, LC_MESSAGES, true, locale);
}

char *dngettext_l(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    locale_t locale
)
{
    return li_dcngettext_impl(domainname, msgid1, msgid2, n, LC_MESSAGES, true, locale);
}

char *dcngettext_l(
    const char *domainname,
    const char *msgid1,
    const char *msgid2,
    unsigned long int n,
    int category,
    locale_t locale
)
{
    return li_dcngettext_impl(domainname, msgid1, msgid2, n, category, true, locale);
}
