#ifndef PLIBC_LIB_POSIX_WORDEXP_CORE_H
#define PLIBC_LIB_POSIX_WORDEXP_CORE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef MICROS_HOST_TEST
typedef struct {
    size_t we_wordc;
    char **we_wordv;
    size_t we_offs;
} plibc_wordexp_t;

#define PLIBC_WRDE_APPEND  0x01
#define PLIBC_WRDE_DOOFFS  0x02
#define PLIBC_WRDE_NOCMD   0x04
#define PLIBC_WRDE_REUSE   0x08
#define PLIBC_WRDE_SHOWERR 0x10
#define PLIBC_WRDE_UNDEF   0x20

#define PLIBC_WRDE_BADCHAR 1
#define PLIBC_WRDE_BADVAL  2
#define PLIBC_WRDE_CMDSUB  3
#define PLIBC_WRDE_NOSPACE 4
#define PLIBC_WRDE_SYNTAX  5
#else
#include <wordexp.h>
typedef wordexp_t plibc_wordexp_t;
#define PLIBC_WRDE_APPEND  WRDE_APPEND
#define PLIBC_WRDE_DOOFFS  WRDE_DOOFFS
#define PLIBC_WRDE_NOCMD   WRDE_NOCMD
#define PLIBC_WRDE_REUSE   WRDE_REUSE
#define PLIBC_WRDE_SHOWERR WRDE_SHOWERR
#define PLIBC_WRDE_UNDEF   WRDE_UNDEF
#define PLIBC_WRDE_BADCHAR WRDE_BADCHAR
#define PLIBC_WRDE_BADVAL  WRDE_BADVAL
#define PLIBC_WRDE_CMDSUB  WRDE_CMDSUB
#define PLIBC_WRDE_NOSPACE WRDE_NOSPACE
#define PLIBC_WRDE_SYNTAX  WRDE_SYNTAX
#endif

struct plibc_wordexp_ops {
    void *ctx;
    const char *(*get_env)(void *ctx, const char *name);
    int (*set_env)(void *ctx, const char *name, const char *val);
    int (*get_user_home)(void *ctx, const char *user, char **out_home);
    int (*run_cmd)(void *ctx, const char *cmd, bool show_err, char **out_buf, size_t *out_len);
    int (*glob_match)(void *ctx, const char *pattern, char ***out_matches, size_t *out_count);
    int (*fnmatch_fn)(const char *pattern, const char *str);
};

int plibc_wordexp_run(
    const char *words,
    plibc_wordexp_t *pwordexp,
    int flags,
    const struct plibc_wordexp_ops *ops
);

void plibc_wordfree_run(plibc_wordexp_t *pwordexp);

#endif
