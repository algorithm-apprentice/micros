#include <ctype.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifdef MICROS_BSD_HOST_TEST
#include "include/bsd/term.h"
#else
#include <term.h>
#endif

struct bsd_cap_entry {
    const char *tc;
    const char *ti;
    const char *val;
};

static const struct bsd_cap_entry k_vt100_caps[] = {
    { "le", "cub1",  "\b" },
    { "nd", "cuf1",  "\033[C" },
    { "up", "cuu1",  "\033[A" },
    { "do", "cud1",  "\n" },
    { "cr", "cr",    "\r" },
    { "bl", "bel",   "\007" },
    { "ce", "el",    "\033[K" },
    { "cd", "ed",    "\033[J" },
    { "cl", "clear", "\033[H\033[2J" },
    { "ho", "home",  "\033[H" },
    { "cm", "cup",   "\033[%i%d;%dH" },
    { "ch", "hpa",   "\033[%i%dG" },
    { "UP", "cuu",   "\033[%dA" },
    { "DO", "cud",   "\033[%dB" },
    { "LE", "cub",   "\033[%dD" },
    { "RI", "cuf",   "\033[%dC" },
    { "dc", "dch1",  "\033[P" },
    { "DC", "dch",   "\033[%dP" },
    { "ic", "ich1",  "\033[@" },
    { "IC", "ich",   "\033[%d@" },
    { "al", "il1",   "\033[L" },
    { "dl", "dl1",   "\033[M" },
    { "so", "smso",  "\033[7m" },
    { "se", "rmso",  "\033[27m" },
    { "md", "bold",  "\033[1m" },
    { "me", "sgr0",  "\033[0m" },
    { "us", "smul",  "\033[4m" },
    { "ue", "rmul",  "\033[24m" },
    { "mr", "rev",   "\033[7m" },
    { "ku", "kcuu1", "\033[A" },
    { "kd", "kcud1", "\033[B" },
    { "kr", "kcuf1", "\033[C" },
    { "kl", "kcub1", "\033[D" },
    { "kh", "khome", "\033[H" },
    { "kH", "kend",  "\033[F" },
    { "kb", "kbs",   "\177" },
    { "kD", "kdch1", "\033[3~" },
    { "sc", "sc",    "\0337" },
    { "rc", "rc",    "\0338" },
};

static TERMINAL bsd_default_term = { "vt100", 0 };
TERMINAL *cur_term = &bsd_default_term;
char PC = '\0';
short ospeed = 0;

static int bsd_term_is_dumb(void)
{
    return (cur_term != NULL && cur_term->is_dumb != 0) ? 1 : 0;
}

int tgetent(char *bp, const char *name)
{
    const char *t = (name != NULL && name[0] != '\0') ? name : "vt100";
    size_t n = strlen(t);

    (void)bp;
    if (n >= sizeof(bsd_default_term.name)) {
        n = sizeof(bsd_default_term.name) - 1U;
    }
    memcpy(bsd_default_term.name, t, n);
    bsd_default_term.name[n] = '\0';
    bsd_default_term.is_dumb = (strcmp(t, "dumb") == 0) ? 1 : 0;
    cur_term = &bsd_default_term;
    return 1;
}

int tgetflag(const char *id)
{
    if (id == NULL) {
        return 0;
    }
    if (strcmp(id, "am") == 0) {
        return 1;
    }
    if (bsd_term_is_dumb()) {
        return 0;
    }
    if (strcmp(id, "xn") == 0 || strcmp(id, "mi") == 0 || strcmp(id, "ms") == 0
        || strcmp(id, "pt") == 0 || strcmp(id, "bs") == 0 || strcmp(id, "km") == 0) {
        return 1;
    }
    return 0;
}

int tgetnum(const char *id)
{
    struct winsize ws;

    if (id == NULL) {
        return -1;
    }
    if (strcmp(id, "co") == 0 || strcmp(id, "cols") == 0) {
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0U) {
            return (int)ws.ws_col;
        }
        const char *env = getenv("COLUMNS");
        if (env != NULL && atoi(env) > 0) {
            return atoi(env);
        }
        return 80;
    }
    if (strcmp(id, "li") == 0 || strcmp(id, "lines") == 0) {
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0U) {
            return (int)ws.ws_row;
        }
        const char *env = getenv("LINES");
        if (env != NULL && atoi(env) > 0) {
            return atoi(env);
        }
        return 24;
    }
    if (strcmp(id, "it") == 0) {
        return 8;
    }
    return -1;
}

static const char *bsd_lookup_cap(const char *id, int use_ti)
{
    if (id == NULL) {
        return NULL;
    }
    if (bsd_term_is_dumb()) {
        if (strcmp(id, "cr") == 0) {
            return "\r";
        }
        if (strcmp(id, "do") == 0 || strcmp(id, "cud1") == 0) {
            return "\n";
        }
        if (strcmp(id, "bl") == 0 || strcmp(id, "bel") == 0) {
            return "\007";
        }
        return NULL;
    }
    for (size_t i = 0U; i < sizeof(k_vt100_caps) / sizeof(k_vt100_caps[0]); ++i) {
        const char *key = use_ti ? k_vt100_caps[i].ti : k_vt100_caps[i].tc;

        if (strcmp(id, key) == 0) {
            return k_vt100_caps[i].val;
        }
    }
    return NULL;
}

char *tgetstr(const char *id, char **area)
{
    const char *val = bsd_lookup_cap(id, 0);

    if (val == NULL) {
        return NULL;
    }
    if (area != NULL && *area != NULL) {
        char *dst = *area;
        size_t n = strlen(val) + 1U;

        memcpy(dst, val, n);
        *area = dst + n;
        return dst;
    }
    return (char *)(uintptr_t)val;
}

char *tgoto(const char *cap, int col, int row)
{
    static char buf[64];
    int args[2];
    int arg_idx = 0;
    size_t pos = 0U;

    if (cap == NULL) {
        buf[0] = '\0';
        return buf;
    }
    args[0] = row;
    args[1] = col;
    for (const char *p = cap; *p != '\0' && pos + 1U < sizeof(buf); ++p) {
        if (*p != '%') {
            buf[pos++] = *p;
            continue;
        }
        ++p;
        if (*p == '\0') {
            break;
        }
        if (*p == '%') {
            buf[pos++] = '%';
        } else if (*p == 'i') {
            args[0] += 1;
            args[1] += 1;
        } else if (*p == 'd') {
            int v = (arg_idx < 2) ? args[arg_idx++] : 0;
            int w = snprintf(buf + pos, sizeof(buf) - pos, "%d", v);

            if (w > 0) {
                size_t add = (size_t)w;
                pos += (pos + add < sizeof(buf)) ? add : (sizeof(buf) - 1U - pos);
            }
        }
    }
    buf[pos] = '\0';
    return buf;
}

int tputs(const char *str, int affcnt, int (*outc)(int))
{
    (void)affcnt;
    if (str == NULL || outc == NULL) {
        return 0;
    }
    while (*str != '\0' && isdigit((unsigned char)*str)) {
        ++str;
    }
    if (*str == '.') {
        ++str;
        while (*str != '\0' && isdigit((unsigned char)*str)) {
            ++str;
        }
    }
    if (*str == '*') {
        ++str;
    }
    while (*str != '\0') {
        (void)outc((unsigned char)*str);
        ++str;
    }
    return 0;
}

int setupterm(const char *term, int fildes, int *errret)
{
    const char *t = term;

    (void)fildes;
    if (t == NULL) {
        t = getenv("TERM");
    }
    (void)tgetent(NULL, t);
    if (errret != NULL) {
        *errret = 1;
    }
    return 0;
}

TERMINAL *set_curterm(TERMINAL *nterm)
{
    TERMINAL *prev = cur_term;

    cur_term = nterm;
    return prev;
}

int del_curterm(TERMINAL *oterm)
{
    if (cur_term == oterm) {
        cur_term = &bsd_default_term;
    }
    return 0;
}

int tigetflag(const char *capname)
{
    return tgetflag(capname);
}

int tigetnum(const char *capname)
{
    return tgetnum(capname);
}

static int bsd_is_known_cap(const char *id)
{
    if (id == NULL) {
        return 0;
    }
    for (size_t i = 0U; i < sizeof(k_vt100_caps) / sizeof(k_vt100_caps[0]); ++i) {
        if (strcmp(id, k_vt100_caps[i].ti) == 0 || strcmp(id, k_vt100_caps[i].tc) == 0) {
            return 1;
        }
    }
    return 0;
}

char *tigetstr(const char *capname)
{
    const char *val = bsd_lookup_cap(capname, 1);

    if (val == NULL) {
        val = bsd_lookup_cap(capname, 0);
    }
    if (val != NULL) {
        return (char *)(uintptr_t)val;
    }
    return bsd_is_known_cap(capname) ? NULL : (char *)-1;
}

char *tparm(const char *str, ...)
{
    va_list ap;
    long p1 = 0;
    long p2 = 0;
    int need = 0;

    if (str != NULL) {
        for (const char *p = str; *p != '\0' && need < 2; ++p) {
            if (*p == '%' && p[1] != '\0') {
                ++p;
                if (*p == 'd') {
                    ++need;
                }
            }
        }
    }
    if (need > 0) {
        va_start(ap, str);
        p1 = va_arg(ap, long);
        if (need > 1) {
            p2 = va_arg(ap, long);
        }
        va_end(ap);
    }
    return tgoto(str, (int)p2, (int)p1);
}

static int bsd_putchar_cb(int c)
{
    return putchar(c);
}

int putp(const char *str)
{
    return tputs(str, 1, bsd_putchar_cb);
}
