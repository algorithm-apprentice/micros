#ifndef PLIBC_LIB_POSIX_SYSDB_CORE_H
#define PLIBC_LIB_POSIX_SYSDB_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_FNM_NOMATCH = 1,
    PLIBC_FNM_PATHNAME = (1 << 0),
    PLIBC_FNM_PERIOD = (1 << 1),
    PLIBC_FNM_NOESCAPE = (1 << 2),
    PLIBC_FNM_CASEFOLD = (1 << 3),
};

enum {
    PLIBC_GLOB_APPEND = (1 << 0),
    PLIBC_GLOB_DOOFFS = (1 << 1),
    PLIBC_GLOB_ERR = (1 << 2),
    PLIBC_GLOB_MARK = (1 << 3),
    PLIBC_GLOB_NOCHECK = (1 << 4),
    PLIBC_GLOB_NOESCAPE = (1 << 5),
    PLIBC_GLOB_NOSORT = (1 << 6),

    PLIBC_GLOB_ABORTED = 1,
    PLIBC_GLOB_NOMATCH = 2,
    PLIBC_GLOB_NOSPACE = 3,
};

enum {
    PLIBC_REG_EXTENDED = (1 << 0),
    PLIBC_REG_ICASE = (1 << 1),
    PLIBC_REG_NOSUB = (1 << 2),
    PLIBC_REG_NEWLINE = (1 << 3),

    PLIBC_REG_NOTBOL = (1 << 0),
    PLIBC_REG_NOTEOL = (1 << 1),
    PLIBC_REG_STARTEND = (1 << 2),

    PLIBC_REG_NOMATCH = 1,
    PLIBC_REG_BADPAT = 2,
    PLIBC_REG_ECOLLATE = 3,
    PLIBC_REG_ECTYPE = 4,
    PLIBC_REG_EESCAPE = 5,
    PLIBC_REG_ESUBREG = 6,
    PLIBC_REG_EBRACK = 7,
    PLIBC_REG_EPAREN = 8,
    PLIBC_REG_EBRACE = 9,
    PLIBC_REG_BADBR = 10,
    PLIBC_REG_ERANGE = 11,
    PLIBC_REG_ESPACE = 12,
    PLIBC_REG_BADRPT = 13,
    PLIBC_REG_INVARG = 14,
};

struct plibc_regex {
    size_t re_nsub;
    void *impl;
};

struct plibc_regmatch {
    int64_t rm_so;
    int64_t rm_eo;
};

struct plibc_glob {
    size_t gl_pathc;
    char **gl_pathv;
    size_t gl_offs;
};

struct plibc_passwd_fields {
    char *pw_name;
    char *pw_passwd;
    uint32_t pw_uid;
    uint32_t pw_gid;
    char *pw_gecos;
    char *pw_dir;
    char *pw_shell;
};

struct plibc_group_fields {
    char *gr_name;
    char *gr_passwd;
    uint32_t gr_gid;
    char **gr_mem;
};

int plibc_fnmatch(const char *pattern, const char *string, int flags);

int plibc_regcomp(
    struct plibc_regex *preg,
    const char *pattern,
    int cflags
);
int plibc_regexec(
    const struct plibc_regex *preg,
    const char *string,
    size_t nmatch,
    struct plibc_regmatch *pmatch,
    int eflags
);
size_t plibc_regerror(
    int errcode,
    const struct plibc_regex *preg,
    char *errbuf,
    size_t errbuf_size
);
void plibc_regfree(struct plibc_regex *preg);

int plibc_glob(
    const char *pattern,
    int flags,
    int (*errfunc)(const char *epath, int eerrno),
    struct plibc_glob *pglob
);
void plibc_globfree(struct plibc_glob *pglob);

int plibc_parse_passwd_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct plibc_passwd_fields *out
);

int plibc_parse_group_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct plibc_group_fields *out
);

int plibc_lookup_passwd_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t uid,
    char *buffer,
    size_t bufsize,
    struct plibc_passwd_fields *out,
    bool *found_out
);

int plibc_lookup_group_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t gid,
    char *buffer,
    size_t bufsize,
    struct plibc_group_fields *out,
    bool *found_out
);

#endif
