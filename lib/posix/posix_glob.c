#include "lib/posix/posix_sysdb_core.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef MICROS_HOST_TEST
#include <glob.h>
#endif

struct pgl_list {
    char **items;
    size_t count;
    size_t cap;
};

static void pgl_list_free(struct pgl_list *list)
{
    for (size_t i = 0; i < list->count; ++i) {
        free(list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool pgl_list_push(struct pgl_list *list, char *item)
{
    if (item == NULL) {
        return false;
    }
    if (list->count == list->cap) {
        size_t ncap;
        char **grown;

        if (list->cap > SIZE_MAX / (2U * sizeof(*grown))) {
            free(item);
            return false;
        }
        ncap = list->cap == 0 ? 16U : list->cap * 2U;
        grown = (char **)realloc(list->items, ncap * sizeof(*grown));

        if (grown == NULL) {
            free(item);
            return false;
        }
        list->items = grown;
        list->cap = ncap;
    }
    list->items[list->count++] = item;
    return true;
}

static char *pgl_strdup_n(const char *s, size_t n)
{
    char *out = (char *)malloc(n + 1U);

    if (out == NULL) {
        return NULL;
    }
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static char *pgl_join(const char *prefix, const char *name)
{
    size_t plen = strlen(prefix);
    size_t nlen = strlen(name);

    if (plen == 0) {
        return pgl_strdup_n(name, nlen);
    }
    {
        bool need_slash = prefix[plen - 1U] != '/';
        char *out = (char *)malloc(plen + (need_slash ? 1U : 0U) + nlen + 1U);

        if (out == NULL) {
            return NULL;
        }
        memcpy(out, prefix, plen);
        if (need_slash) {
            out[plen++] = '/';
        }
        memcpy(out + plen, name, nlen + 1U);
        return out;
    }
}

static bool pgl_seg_has_meta(const char *seg, bool noescape)
{
    for (const char *p = seg; *p != '\0'; ++p) {
        if (!noescape && *p == '\\' && p[1] != '\0') {
            ++p;
            continue;
        }
        if (*p == '*' || *p == '?' || *p == '[') {
            return true;
        }
    }
    return false;
}

static char *pgl_unescape(const char *seg, bool noescape)
{
    size_t len = strlen(seg);
    char *out = (char *)malloc(len + 1U);
    size_t j = 0;

    if (out == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!noescape && seg[i] == '\\' && i + 1U < len) {
            ++i;
        }
        out[j++] = seg[i];
    }
    out[j] = '\0';
    return out;
}

static int pgl_cmp_str(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int micros_posix_glob(
    const char *pattern,
    int flags,
    int (*errfunc)(const char *epath, int eerrno),
    struct micros_posix_glob *pglob
)
{
    bool append = (flags & MICROS_POSIX_GLOB_APPEND) != 0;
    bool dooffs = (flags & MICROS_POSIX_GLOB_DOOFFS) != 0;
    bool noescape = (flags & MICROS_POSIX_GLOB_NOESCAPE) != 0;
    bool mark = (flags & MICROS_POSIX_GLOB_MARK) != 0;
    bool nosort = (flags & MICROS_POSIX_GLOB_NOSORT) != 0;
    bool nocheck = (flags & MICROS_POSIX_GLOB_NOCHECK) != 0;
    bool err_stop = (flags & MICROS_POSIX_GLOB_ERR) != 0;
    size_t offs = 0U;
    struct pgl_list cur = {0};
    struct pgl_list next = {0};
    const char *p;
    bool trailing_slash = false;
    size_t plen;
    int status = 0;

    if (pattern == NULL || pglob == NULL) {
        return MICROS_POSIX_GLOB_NOMATCH;
    }
    if (!append) {
        offs = dooffs ? pglob->gl_offs : 0U;
        pglob->gl_pathc = 0;
        pglob->gl_pathv = NULL;
        pglob->gl_offs = offs;
    } else {
        offs = pglob->gl_offs;
    }
    plen = strlen(pattern);
    if (plen == 0) {
        return MICROS_POSIX_GLOB_NOMATCH;
    }
    trailing_slash = (pattern[plen - 1U] == '/');

    /* Initialize prefix list: "/" for absolute patterns, "" for relative patterns. */
    p = pattern;
    if (*p == '/') {
        if (!pgl_list_push(&cur, pgl_strdup_n("/", 1U))) {
            return MICROS_POSIX_GLOB_NOSPACE;
        }
        while (*p == '/') {
            ++p;
        }
    } else {
        if (!pgl_list_push(&cur, pgl_strdup_n("", 0U))) {
            return MICROS_POSIX_GLOB_NOSPACE;
        }
    }

    while (*p != '\0' && cur.count > 0) {
        const char *seg_end = p;
        char *seg;
        bool is_last;
        bool has_meta;

        while (*seg_end != '\0' && *seg_end != '/') {
            ++seg_end;
        }
        seg = pgl_strdup_n(p, (size_t)(seg_end - p));
        if (seg == NULL) {
            status = MICROS_POSIX_GLOB_NOSPACE;
            break;
        }
        p = seg_end;
        while (*p == '/') {
            ++p;
        }
        is_last = (*p == '\0');
        has_meta = pgl_seg_has_meta(seg, noescape);

        for (size_t i = 0; i < cur.count; ++i) {
            const char *prefix = cur.items[i];

            if (!has_meta) {
                char *lit = pgl_unescape(seg, noescape);
                char *cand;
                struct stat st;

                if (lit == NULL) {
                    status = MICROS_POSIX_GLOB_NOSPACE;
                    break;
                }
                cand = pgl_join(prefix, lit);
                free(lit);
                if (cand == NULL) {
                    status = MICROS_POSIX_GLOB_NOSPACE;
                    break;
                }
                if (
                    (!is_last || trailing_slash)
                    ? (stat(cand, &st) == 0 && S_ISDIR(st.st_mode))
                    : (lstat(cand, &st) == 0)
                ) {
                    if (!pgl_list_push(&next, cand)) {
                        status = MICROS_POSIX_GLOB_NOSPACE;
                        break;
                    }
                } else {
                    free(cand);
                }
            } else {
                const char *dir_path = prefix[0] != '\0' ? prefix : ".";
                DIR *dir = opendir(dir_path);
                struct dirent *ent;
                int fnm_flags = MICROS_POSIX_FNM_PERIOD
                    | (noescape ? MICROS_POSIX_FNM_NOESCAPE : 0);

                if (dir == NULL) {
                    int saved_err = errno;

                    if ((errfunc != NULL && errfunc(dir_path, saved_err) != 0) || err_stop) {
                        status = MICROS_POSIX_GLOB_ABORTED;
                        break;
                    }
                    continue;
                }
                while ((ent = readdir(dir)) != NULL) {
                    if (micros_posix_fnmatch(seg, ent->d_name, fnm_flags) != 0) {
                        continue;
                    }
                    {
                        char *cand = pgl_join(prefix, ent->d_name);

                        if (cand == NULL) {
                            status = MICROS_POSIX_GLOB_NOSPACE;
                            break;
                        }
                        if (!is_last || trailing_slash) {
                            struct stat st;

                            if (stat(cand, &st) != 0 || !S_ISDIR(st.st_mode)) {
                                free(cand);
                                continue;
                            }
                        }
                        if (!pgl_list_push(&next, cand)) {
                            status = MICROS_POSIX_GLOB_NOSPACE;
                            break;
                        }
                    }
                }
                (void)closedir(dir);
                if (status != 0) {
                    break;
                }
            }
        }
        free(seg);
        pgl_list_free(&cur);
        cur = next;
        memset(&next, 0, sizeof(next));
        if (status != 0) {
            break;
        }
    }

    if (status != 0) {
        pgl_list_free(&cur);
        pgl_list_free(&next);
        return status;
    }

    /* Apply GLOB_MARK or preserve trailing '/' on directory matches. */
    for (size_t i = 0; i < cur.count; ++i) {
        size_t len = strlen(cur.items[i]);

        if (len > 0 && cur.items[i][len - 1U] != '/') {
            bool append_slash = trailing_slash;

            if (!append_slash && mark) {
                struct stat st;

                if (stat(cur.items[i], &st) == 0 && S_ISDIR(st.st_mode)) {
                    append_slash = true;
                }
            }
            if (append_slash) {
                char *marked = (char *)malloc(len + 2U);

                if (marked == NULL) {
                    pgl_list_free(&cur);
                    return MICROS_POSIX_GLOB_NOSPACE;
                }
                memcpy(marked, cur.items[i], len);
                marked[len] = '/';
                marked[len + 1U] = '\0';
                free(cur.items[i]);
                cur.items[i] = marked;
            }
        }
    }

    if (cur.count == 0) {
        if (!nocheck) {
            pgl_list_free(&cur);
            return MICROS_POSIX_GLOB_NOMATCH;
        }
        if (!pgl_list_push(&cur, pgl_strdup_n(pattern, plen))) {
            pgl_list_free(&cur);
            return MICROS_POSIX_GLOB_NOSPACE;
        }
    } else if (!nosort && cur.count > 1) {
        qsort(cur.items, cur.count, sizeof(cur.items[0]), pgl_cmp_str);
    }

    /* Merge into pglob->gl_pathv (respecting GLOB_APPEND and GLOB_DOOFFS). */
    {
        size_t old_count = append ? pglob->gl_pathc : 0U;
        size_t total;
        char **vec;

        if (
            offs > SIZE_MAX - old_count
            || (offs + old_count) > SIZE_MAX - cur.count
            || (offs + old_count + cur.count) > SIZE_MAX - 1U
        ) {
            pgl_list_free(&cur);
            return MICROS_POSIX_GLOB_NOSPACE;
        }
        total = offs + old_count + cur.count + 1U;
        if (total > SIZE_MAX / sizeof(char *)) {
            pgl_list_free(&cur);
            return MICROS_POSIX_GLOB_NOSPACE;
        }
        vec = (char **)calloc(total, sizeof(char *));
        if (vec == NULL) {
            pgl_list_free(&cur);
            return MICROS_POSIX_GLOB_NOSPACE;
        }
        if (append && pglob->gl_pathv != NULL) {
            for (size_t i = 0; i < offs + old_count; ++i) {
                vec[i] = pglob->gl_pathv[i];
            }
            free(pglob->gl_pathv);
        }
        for (size_t i = 0; i < cur.count; ++i) {
            vec[offs + old_count + i] = cur.items[i];
        }
        vec[offs + old_count + cur.count] = NULL;
        free(cur.items);
        pglob->gl_pathv = vec;
        pglob->gl_pathc = old_count + cur.count;
        return 0;
    }
}

void micros_posix_globfree(struct micros_posix_glob *pglob)
{
    if (pglob == NULL || pglob->gl_pathv == NULL) {
        return;
    }
    for (size_t i = 0; i < pglob->gl_pathc; ++i) {
        free(pglob->gl_pathv[pglob->gl_offs + i]);
    }
    free(pglob->gl_pathv);
    pglob->gl_pathv = NULL;
    pglob->gl_pathc = 0;
}

#ifndef MICROS_HOST_TEST
_Static_assert(MICROS_POSIX_GLOB_APPEND == GLOB_APPEND, "GLOB_APPEND mismatch");
_Static_assert(MICROS_POSIX_GLOB_DOOFFS == GLOB_DOOFFS, "GLOB_DOOFFS mismatch");
_Static_assert(MICROS_POSIX_GLOB_ERR == GLOB_ERR, "GLOB_ERR mismatch");
_Static_assert(MICROS_POSIX_GLOB_MARK == GLOB_MARK, "GLOB_MARK mismatch");
_Static_assert(MICROS_POSIX_GLOB_NOCHECK == GLOB_NOCHECK, "GLOB_NOCHECK mismatch");
_Static_assert(MICROS_POSIX_GLOB_NOESCAPE == GLOB_NOESCAPE, "GLOB_NOESCAPE mismatch");
_Static_assert(MICROS_POSIX_GLOB_NOSORT == GLOB_NOSORT, "GLOB_NOSORT mismatch");
_Static_assert(MICROS_POSIX_GLOB_ABORTED == GLOB_ABORTED, "GLOB_ABORTED mismatch");
_Static_assert(MICROS_POSIX_GLOB_NOMATCH == GLOB_NOMATCH, "GLOB_NOMATCH mismatch");
_Static_assert(MICROS_POSIX_GLOB_NOSPACE == GLOB_NOSPACE, "GLOB_NOSPACE mismatch");
int glob(
    const char *restrict pattern,
    int flags,
    int (*errfunc)(const char *epath, int eerrno),
    glob_t *restrict pglob
)
{
    struct micros_posix_glob tmp;
    int rc;

    if (pglob == NULL) {
        return GLOB_NOMATCH;
    }
    tmp.gl_pathc = pglob->gl_pathc;
    tmp.gl_pathv = pglob->gl_pathv;
    tmp.gl_offs = pglob->gl_offs;
    rc = micros_posix_glob(pattern, flags, errfunc, &tmp);
    pglob->gl_pathc = tmp.gl_pathc;
    pglob->gl_pathv = tmp.gl_pathv;
    pglob->gl_offs = tmp.gl_offs;
    return rc;
}

void globfree(glob_t *pglob)
{
    struct micros_posix_glob tmp;

    if (pglob == NULL) {
        return;
    }
    tmp.gl_pathc = pglob->gl_pathc;
    tmp.gl_pathv = pglob->gl_pathv;
    tmp.gl_offs = pglob->gl_offs;
    micros_posix_globfree(&tmp);
    pglob->gl_pathc = 0;
    pglob->gl_pathv = NULL;
}
#endif
