#ifndef _MICROS_POSIX_REGEX_H
#define _MICROS_POSIX_REGEX_H

#include <stddef.h>
#include <sys/types.h>

typedef ssize_t regoff_t;

typedef struct {
    size_t re_nsub;
    void *__re_impl;
} regex_t;

typedef struct {
    regoff_t rm_so;
    regoff_t rm_eo;
} regmatch_t;

#define REG_BASIC 0
#define REG_GNU 0
#define REG_EXTENDED (1 << 0)
#define REG_ICASE (1 << 1)
#define REG_NOSUB (1 << 2)
#define REG_NEWLINE (1 << 3)

#define REG_NOTBOL (1 << 0)
#define REG_NOTEOL (1 << 1)
#define REG_STARTEND (1 << 2)

#define REG_NOMATCH 1
#define REG_BADPAT 2
#define REG_ECOLLATE 3
#define REG_ECTYPE 4
#define REG_EESCAPE 5
#define REG_ESUBREG 6
#define REG_EBRACK 7
#define REG_EPAREN 8
#define REG_EBRACE 9
#define REG_BADBR 10
#define REG_ERANGE 11
#define REG_ESPACE 12
#define REG_BADRPT 13
#define REG_INVARG 14

int regcomp(regex_t *restrict preg, const char *restrict pattern, int cflags);
int regexec(
    const regex_t *restrict preg,
    const char *restrict string,
    size_t nmatch,
    regmatch_t pmatch[restrict],
    int eflags
);
size_t regerror(
    int errcode,
    const regex_t *restrict preg,
    char *restrict errbuf,
    size_t errbuf_size
);
void regfree(regex_t *preg);

#endif
