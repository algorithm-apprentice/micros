#ifndef MICROS_LIB_POSIX_SYSDB_CORE_H
#define MICROS_LIB_POSIX_SYSDB_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_POSIX_FNM_NOMATCH = 1,
    MICROS_POSIX_FNM_PATHNAME = (1 << 0),
    MICROS_POSIX_FNM_PERIOD = (1 << 1),
    MICROS_POSIX_FNM_NOESCAPE = (1 << 2),
};

enum {
    MICROS_POSIX_GLOB_APPEND = (1 << 0),
    MICROS_POSIX_GLOB_DOOFFS = (1 << 1),
    MICROS_POSIX_GLOB_ERR = (1 << 2),
    MICROS_POSIX_GLOB_MARK = (1 << 3),
    MICROS_POSIX_GLOB_NOCHECK = (1 << 4),
    MICROS_POSIX_GLOB_NOESCAPE = (1 << 5),
    MICROS_POSIX_GLOB_NOSORT = (1 << 6),

    MICROS_POSIX_GLOB_ABORTED = 1,
    MICROS_POSIX_GLOB_NOMATCH = 2,
    MICROS_POSIX_GLOB_NOSPACE = 3,
};

enum {
    MICROS_POSIX_REG_EXTENDED = (1 << 0),
    MICROS_POSIX_REG_ICASE = (1 << 1),
    MICROS_POSIX_REG_NOSUB = (1 << 2),
    MICROS_POSIX_REG_NEWLINE = (1 << 3),

    MICROS_POSIX_REG_NOTBOL = (1 << 0),
    MICROS_POSIX_REG_NOTEOL = (1 << 1),

    MICROS_POSIX_REG_NOMATCH = 1,
    MICROS_POSIX_REG_BADPAT = 2,
    MICROS_POSIX_REG_ECOLLATE = 3,
    MICROS_POSIX_REG_ECTYPE = 4,
    MICROS_POSIX_REG_EESCAPE = 5,
    MICROS_POSIX_REG_ESUBREG = 6,
    MICROS_POSIX_REG_EBRACK = 7,
    MICROS_POSIX_REG_EPAREN = 8,
    MICROS_POSIX_REG_EBRACE = 9,
    MICROS_POSIX_REG_BADBR = 10,
    MICROS_POSIX_REG_ERANGE = 11,
    MICROS_POSIX_REG_ESPACE = 12,
    MICROS_POSIX_REG_BADRPT = 13,
};

struct micros_posix_regex {
    size_t re_nsub;
    void *impl;
};

struct micros_posix_regmatch {
    int64_t rm_so;
    int64_t rm_eo;
};

struct micros_posix_glob {
    size_t gl_pathc;
    char **gl_pathv;
    size_t gl_offs;
};

struct micros_posix_passwd_fields {
    char *pw_name;
    char *pw_passwd;
    uint32_t pw_uid;
    uint32_t pw_gid;
    char *pw_gecos;
    char *pw_dir;
    char *pw_shell;
};

struct micros_posix_group_fields {
    char *gr_name;
    char *gr_passwd;
    uint32_t gr_gid;
    char **gr_mem;
};

int micros_posix_fnmatch(const char *pattern, const char *string, int flags);

int micros_posix_regcomp(
    struct micros_posix_regex *preg,
    const char *pattern,
    int cflags
);
int micros_posix_regexec(
    const struct micros_posix_regex *preg,
    const char *string,
    size_t nmatch,
    struct micros_posix_regmatch *pmatch,
    int eflags
);
size_t micros_posix_regerror(
    int errcode,
    const struct micros_posix_regex *preg,
    char *errbuf,
    size_t errbuf_size
);
void micros_posix_regfree(struct micros_posix_regex *preg);

int micros_posix_glob(
    const char *pattern,
    int flags,
    int (*errfunc)(const char *epath, int eerrno),
    struct micros_posix_glob *pglob
);
void micros_posix_globfree(struct micros_posix_glob *pglob);

int micros_posix_parse_passwd_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct micros_posix_passwd_fields *out
);

int micros_posix_parse_group_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct micros_posix_group_fields *out
);

int micros_posix_lookup_passwd_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t uid,
    char *buffer,
    size_t bufsize,
    struct micros_posix_passwd_fields *out,
    bool *found_out
);

int micros_posix_lookup_group_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t gid,
    char *buffer,
    size_t bufsize,
    struct micros_posix_group_fields *out,
    bool *found_out
);

#endif
