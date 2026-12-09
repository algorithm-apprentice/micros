#include "lib/posix/posix_sysdb_core.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MICROS_HOST_TEST
#include <grp.h>
#include <pwd.h>
#include <unistd.h>
#endif

enum {
    PPG_MAX_LINE = 2048,
};

static const char ppg_fallback_passwd[] = "root:x:0:0:root:/:/bin/sh";
static const char ppg_fallback_group[] = "root:x:0:root";

static bool ppg_parse_u32(const char *start, size_t len, uint32_t *out)
{
    uint64_t val = 0;

    if (len == 0) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)start[i])) {
            return false;
        }
        val = val * 10U + (uint64_t)(start[i] - '0');
        if (val > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)val;
    return true;
}

static size_t ppg_trim_eol(const char *line)
{
    size_t len = strlen(line);

    while (len > 0 && (line[len - 1U] == '\n' || line[len - 1U] == '\r')) {
        --len;
    }
    return len;
}

static bool ppg_split_fields(
    const char *line,
    int expected,
    const char **fstart,
    size_t *flen
)
{
    size_t len = ppg_trim_eol(line);
    size_t pos = 0;

    if (len == 0 || line[0] == '#') {
        return false;
    }
    for (int f = 0; f < expected; ++f) {
        size_t start = pos;

        while (pos < len && line[pos] != ':') {
            ++pos;
        }
        fstart[f] = line + start;
        flen[f] = pos - start;
        if (f < expected - 1) {
            if (pos >= len || line[pos] != ':') {
                return false;
            }
            ++pos;
        } else if (pos != len) {
            return false;
        }
    }
    return true;
}

int micros_posix_parse_passwd_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct micros_posix_passwd_fields *out
)
{
    const char *fstart[7];
    size_t flen[7];
    size_t needed;
    uint32_t uid = 0;
    uint32_t gid = 0;
    char *dst;

    if (line == NULL || buffer == NULL || out == NULL) {
        return EINVAL;
    }
    if (!ppg_split_fields(line, 7, fstart, flen)) {
        return EINVAL;
    }
    if (
        flen[0] == 0
        || !ppg_parse_u32(fstart[2], flen[2], &uid)
        || !ppg_parse_u32(fstart[3], flen[3], &gid)
    ) {
        return EINVAL;
    }
    needed = (flen[0] + 1U) + (flen[1] + 1U) + (flen[4] + 1U) + (flen[5] + 1U) + (flen[6] + 1U);
    if (needed > bufsize) {
        return ERANGE;
    }
    dst = buffer;
    out->pw_name = dst;
    memcpy(dst, fstart[0], flen[0]);
    dst[flen[0]] = '\0';
    dst += flen[0] + 1U;

    out->pw_passwd = dst;
    memcpy(dst, fstart[1], flen[1]);
    dst[flen[1]] = '\0';
    dst += flen[1] + 1U;

    out->pw_uid = uid;
    out->pw_gid = gid;

    out->pw_gecos = dst;
    memcpy(dst, fstart[4], flen[4]);
    dst[flen[4]] = '\0';
    dst += flen[4] + 1U;

    out->pw_dir = dst;
    memcpy(dst, fstart[5], flen[5]);
    dst[flen[5]] = '\0';
    dst += flen[5] + 1U;

    out->pw_shell = dst;
    memcpy(dst, fstart[6], flen[6]);
    dst[flen[6]] = '\0';
    return 0;
}

int micros_posix_parse_group_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct micros_posix_group_fields *out
)
{
    const char *fstart[4];
    size_t flen[4];
    uint32_t gid = 0;
    size_t nmem = 0;
    size_t mem_bytes = 0;
    size_t str_bytes;
    uintptr_t base;
    uintptr_t aligned;
    size_t pad;
    size_t ptr_bytes;
    char *dst;
    char **mem_vec;

    if (line == NULL || buffer == NULL || out == NULL) {
        return EINVAL;
    }
    if (!ppg_split_fields(line, 4, fstart, flen)) {
        return EINVAL;
    }
    if (flen[0] == 0 || !ppg_parse_u32(fstart[2], flen[2], &gid)) {
        return EINVAL;
    }
    if (flen[3] > 0) {
        size_t i = 0;

        while (i < flen[3]) {
            size_t s = i;

            while (i < flen[3] && fstart[3][i] != ',') {
                ++i;
            }
            if (i > s) {
                ++nmem;
                mem_bytes += (i - s) + 1U;
            }
            if (i < flen[3] && fstart[3][i] == ',') {
                ++i;
            }
        }
    }
    base = (uintptr_t)buffer;
    aligned = (base + (sizeof(char *) - 1U)) & ~(uintptr_t)(sizeof(char *) - 1U);
    pad = (size_t)(aligned - base);
    ptr_bytes = (nmem + 1U) * sizeof(char *);
    str_bytes = (flen[0] + 1U) + (flen[1] + 1U) + mem_bytes;
    if (pad > bufsize || ptr_bytes > bufsize - pad || str_bytes > bufsize - pad - ptr_bytes) {
        return ERANGE;
    }
    mem_vec = (char **)aligned;
    dst = (char *)aligned + ptr_bytes;

    out->gr_name = dst;
    memcpy(dst, fstart[0], flen[0]);
    dst[flen[0]] = '\0';
    dst += flen[0] + 1U;

    out->gr_passwd = dst;
    memcpy(dst, fstart[1], flen[1]);
    dst[flen[1]] = '\0';
    dst += flen[1] + 1U;

    out->gr_gid = gid;
    out->gr_mem = mem_vec;
    {
        size_t m = 0;
        size_t i = 0;

        while (i < flen[3]) {
            size_t s = i;

            while (i < flen[3] && fstart[3][i] != ',') {
                ++i;
            }
            if (i > s) {
                size_t mlen = i - s;

                mem_vec[m++] = dst;
                memcpy(dst, fstart[3] + s, mlen);
                dst[mlen] = '\0';
                dst += mlen + 1U;
            }
            if (i < flen[3] && fstart[3][i] == ',') {
                ++i;
            }
        }
        mem_vec[m] = NULL;
    }
    return 0;
}

/*
 * Reads one complete line up to PPG_MAX_LINE bytes into a dynamically grown
 * heap buffer. Returns:
 *   1 if a complete line was read (*truncated_out == false),
 *   1 with *truncated_out == true if the line exceeded PPG_MAX_LINE (drained to '\n'),
 *   0 on EOF,
 *  -1 on OOM or read error.
 */
static int ppg_read_line(FILE *fp, char **buf_io, size_t *cap_io, bool *truncated_out)
{
    size_t len = 0;
    int ch;

    *truncated_out = false;
    for (;;) {
        ch = fgetc(fp);
        if (ch == EOF) {
            if (ferror(fp)) {
                return -1;
            }
            if (len == 0) {
                return 0;
            }
            break;
        }
        if (len >= PPG_MAX_LINE) {
            *truncated_out = true;
            while (ch != '\n' && ch != EOF) {
                ch = fgetc(fp);
            }
            if (ferror(fp)) {
                return -1;
            }
            return 1;
        }
        if (len + 2U > *cap_io) {
            size_t ncap = *cap_io == 0 ? 256U : (*cap_io) * 2U;
            char *grown;

            if (ncap > PPG_MAX_LINE + 2U) {
                ncap = PPG_MAX_LINE + 2U;
            }
            grown = (char *)realloc(*buf_io, ncap);
            if (grown == NULL) {
                return -1;
            }
            *buf_io = grown;
            *cap_io = ncap;
        }
        (*buf_io)[len++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    (*buf_io)[len] = '\0';
    return 1;
}

static bool ppg_raw_passwd_matches(const char *line, bool by_name, const char *name, uint32_t uid)
{
    const char *fstart[7];
    size_t flen[7];
    uint32_t parsed_uid = 0;
    uint32_t parsed_gid = 0;

    if (!ppg_split_fields(line, 7, fstart, flen)) {
        return false;
    }
    if (
        flen[0] == 0
        || !ppg_parse_u32(fstart[2], flen[2], &parsed_uid)
        || !ppg_parse_u32(fstart[3], flen[3], &parsed_gid)
    ) {
        return false;
    }
    if (by_name) {
        size_t nlen = strlen(name);

        return flen[0] == nlen && memcmp(fstart[0], name, nlen) == 0;
    }
    return parsed_uid == uid;
}

static bool ppg_raw_group_matches(const char *line, bool by_name, const char *name, uint32_t gid)
{
    const char *fstart[4];
    size_t flen[4];
    uint32_t parsed_gid = 0;

    if (!ppg_split_fields(line, 4, fstart, flen)) {
        return false;
    }
    if (flen[0] == 0 || !ppg_parse_u32(fstart[2], flen[2], &parsed_gid)) {
        return false;
    }
    if (by_name) {
        size_t nlen = strlen(name);

        return flen[0] == nlen && memcmp(fstart[0], name, nlen) == 0;
    }
    return parsed_gid == gid;
}

int micros_posix_lookup_passwd_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t uid,
    char *buffer,
    size_t bufsize,
    struct micros_posix_passwd_fields *out,
    bool *found_out
)
{
    int saved_errno = errno;
    FILE *fp;

    if (
        path == NULL || buffer == NULL || out == NULL || found_out == NULL
        || (by_name && name == NULL)
    ) {
        if (found_out != NULL) *found_out = false;
        return EINVAL;
    }
    *found_out = false;
    fp = fopen(path, "r");
    if (fp == NULL) {
        int open_err = errno;

        if (open_err != ENOENT) {
            errno = saved_errno;
            return open_err;
        }
        errno = saved_errno;
        if (ppg_raw_passwd_matches(ppg_fallback_passwd, by_name, name, uid)) {
            int rc = micros_posix_parse_passwd_line(ppg_fallback_passwd, buffer, bufsize, out);

            if (rc != 0) {
                return rc;
            }
            *found_out = true;
        }
        return 0;
    }
    {
        char *line = NULL;
        size_t cap = 0;
        bool truncated = false;
        int r;
        int err = 0;

        while ((r = ppg_read_line(fp, &line, &cap, &truncated)) > 0) {
            if (truncated) {
                continue;
            }
            if (ppg_raw_passwd_matches(line, by_name, name, uid)) {
                int rc = micros_posix_parse_passwd_line(line, buffer, bufsize, out);

                if (rc != 0) {
                    err = rc;
                } else {
                    *found_out = true;
                }
                break;
            }
        }
        if (r < 0) {
            err = ferror(fp) ? EIO : ENOMEM;
        }
        free(line);
        (void)fclose(fp);
        errno = saved_errno;
        return err;
    }
}

int micros_posix_lookup_group_file(
    const char *path,
    bool by_name,
    const char *name,
    uint32_t gid,
    char *buffer,
    size_t bufsize,
    struct micros_posix_group_fields *out,
    bool *found_out
)
{
    int saved_errno = errno;
    FILE *fp;

    if (
        path == NULL || buffer == NULL || out == NULL || found_out == NULL
        || (by_name && name == NULL)
    ) {
        if (found_out != NULL) *found_out = false;
        return EINVAL;
    }
    *found_out = false;
    fp = fopen(path, "r");
    if (fp == NULL) {
        int open_err = errno;

        if (open_err != ENOENT) {
            errno = saved_errno;
            return open_err;
        }
        errno = saved_errno;
        if (ppg_raw_group_matches(ppg_fallback_group, by_name, name, gid)) {
            int rc = micros_posix_parse_group_line(ppg_fallback_group, buffer, bufsize, out);

            if (rc != 0) {
                return rc;
            }
            *found_out = true;
        }
        return 0;
    }
    {
        char *line = NULL;
        size_t cap = 0;
        bool truncated = false;
        int r;
        int err = 0;

        while ((r = ppg_read_line(fp, &line, &cap, &truncated)) > 0) {
            if (truncated) {
                continue;
            }
            if (ppg_raw_group_matches(line, by_name, name, gid)) {
                int rc = micros_posix_parse_group_line(line, buffer, bufsize, out);

                if (rc != 0) {
                    err = rc;
                } else {
                    *found_out = true;
                }
                break;
            }
        }
        if (r < 0) {
            err = ferror(fp) ? EIO : ENOMEM;
        }
        free(line);
        (void)fclose(fp);
        errno = saved_errno;
        return err;
    }
}

#ifndef MICROS_HOST_TEST

static void ppg_copy_pw(struct passwd *dst, const struct micros_posix_passwd_fields *src)
{
    dst->pw_name = src->pw_name;
    dst->pw_passwd = src->pw_passwd;
    dst->pw_uid = (uid_t)src->pw_uid;
    dst->pw_gid = (gid_t)src->pw_gid;
    dst->pw_gecos = src->pw_gecos;
    dst->pw_dir = src->pw_dir;
    dst->pw_shell = src->pw_shell;
}

static void ppg_copy_gr(struct group *dst, const struct micros_posix_group_fields *src)
{
    dst->gr_name = src->gr_name;
    dst->gr_passwd = src->gr_passwd;
    dst->gr_gid = (gid_t)src->gr_gid;
    dst->gr_mem = src->gr_mem;
}

int getpwnam_r(
    const char *name,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    struct micros_posix_passwd_fields fields;
    bool found = false;
    int rc;

    if (pwd == NULL || result == NULL) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    rc = micros_posix_lookup_passwd_file(
        "/etc/passwd", true, name, 0, buffer, bufsize, &fields, &found
    );
    if (rc == 0 && found) {
        ppg_copy_pw(pwd, &fields);
        *result = pwd;
    }
    return rc;
}

int getpwuid_r(
    uid_t uid,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    struct micros_posix_passwd_fields fields;
    bool found = false;
    int rc;

    if (pwd == NULL || result == NULL) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    rc = micros_posix_lookup_passwd_file(
        "/etc/passwd", false, NULL, (uint32_t)uid, buffer, bufsize, &fields, &found
    );
    if (rc == 0 && found) {
        ppg_copy_pw(pwd, &fields);
        *result = pwd;
    }
    return rc;
}

int getgrnam_r(
    const char *name,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
)
{
    struct micros_posix_group_fields fields;
    bool found = false;
    int rc;

    if (grp == NULL || result == NULL) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    rc = micros_posix_lookup_group_file(
        "/etc/group", true, name, 0, buffer, bufsize, &fields, &found
    );
    if (rc == 0 && found) {
        ppg_copy_gr(grp, &fields);
        *result = grp;
    }
    return rc;
}

int getgrgid_r(
    gid_t gid,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
)
{
    struct micros_posix_group_fields fields;
    bool found = false;
    int rc;

    if (grp == NULL || result == NULL) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    rc = micros_posix_lookup_group_file(
        "/etc/group", false, NULL, (uint32_t)gid, buffer, bufsize, &fields, &found
    );
    if (rc == 0 && found) {
        ppg_copy_gr(grp, &fields);
        *result = grp;
    }
    return rc;
}

static struct passwd ppg_static_pw;
static char *ppg_static_pw_buf;
static FILE *ppg_pw_fp;
static bool ppg_pw_fallback_done;

static struct group ppg_static_gr;
static char *ppg_static_gr_buf;
static FILE *ppg_gr_fp;
static bool ppg_gr_fallback_done;

enum {
    PPG_STATIC_BUF_SIZE = 1024,
};

static bool ppg_ensure_pw_buf(void)
{
    if (ppg_static_pw_buf == NULL) {
        ppg_static_pw_buf = (char *)malloc(PPG_STATIC_BUF_SIZE);
    }
    return ppg_static_pw_buf != NULL;
}

static bool ppg_ensure_gr_buf(void)
{
    if (ppg_static_gr_buf == NULL) {
        ppg_static_gr_buf = (char *)malloc(PPG_STATIC_BUF_SIZE);
    }
    return ppg_static_gr_buf != NULL;
}

struct passwd *getpwnam(const char *name)
{
    struct passwd *res = NULL;
    int err;

    if (!ppg_ensure_pw_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    err = getpwnam_r(name, &ppg_static_pw, ppg_static_pw_buf, PPG_STATIC_BUF_SIZE, &res);
    if (err != 0) {
        errno = err;
        return NULL;
    }
    return res;
}

struct passwd *getpwuid(uid_t uid)
{
    struct passwd *res = NULL;
    int err;

    if (!ppg_ensure_pw_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    err = getpwuid_r(uid, &ppg_static_pw, ppg_static_pw_buf, PPG_STATIC_BUF_SIZE, &res);
    if (err != 0) {
        errno = err;
        return NULL;
    }
    return res;
}

void setpwent(void)
{
    if (ppg_pw_fp != NULL) {
        (void)fclose(ppg_pw_fp);
        ppg_pw_fp = NULL;
    }
    ppg_pw_fallback_done = false;
}

void endpwent(void)
{
    setpwent();
}

struct passwd *getpwent(void)
{
    struct micros_posix_passwd_fields fields;

    if (!ppg_ensure_pw_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    if (ppg_pw_fp == NULL) {
        int saved_errno = errno;

        if (ppg_pw_fallback_done) {
            return NULL;
        }
        ppg_pw_fp = fopen("/etc/passwd", "r");
        if (ppg_pw_fp == NULL) {
            int open_err = errno;

            ppg_pw_fallback_done = true;
            if (open_err != ENOENT) {
                return NULL;
            }
            errno = saved_errno;
            if (
                micros_posix_parse_passwd_line(
                    ppg_fallback_passwd, ppg_static_pw_buf, PPG_STATIC_BUF_SIZE, &fields
                ) != 0
            ) {
                return NULL;
            }
            ppg_copy_pw(&ppg_static_pw, &fields);
            return &ppg_static_pw;
        }
    }
    {
        char *line = NULL;
        size_t cap = 0;
        bool truncated = false;
        int r;

        while ((r = ppg_read_line(ppg_pw_fp, &line, &cap, &truncated)) > 0) {
            if (truncated) {
                continue;
            }
            if (
                micros_posix_parse_passwd_line(
                    line, ppg_static_pw_buf, PPG_STATIC_BUF_SIZE, &fields
                ) == 0
            ) {
                free(line);
                ppg_copy_pw(&ppg_static_pw, &fields);
                return &ppg_static_pw;
            }
        }
        free(line);
        if (r < 0) {
            errno = ferror(ppg_pw_fp) ? EIO : ENOMEM;
        }
        return NULL;
    }
}

struct group *getgrnam(const char *name)
{
    struct group *res = NULL;
    int err;

    if (!ppg_ensure_gr_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    err = getgrnam_r(name, &ppg_static_gr, ppg_static_gr_buf, PPG_STATIC_BUF_SIZE, &res);
    if (err != 0) {
        errno = err;
        return NULL;
    }
    return res;
}

struct group *getgrgid(gid_t gid)
{
    struct group *res = NULL;
    int err;

    if (!ppg_ensure_gr_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    err = getgrgid_r(gid, &ppg_static_gr, ppg_static_gr_buf, PPG_STATIC_BUF_SIZE, &res);
    if (err != 0) {
        errno = err;
        return NULL;
    }
    return res;
}

void setgrent(void)
{
    if (ppg_gr_fp != NULL) {
        (void)fclose(ppg_gr_fp);
        ppg_gr_fp = NULL;
    }
    ppg_gr_fallback_done = false;
}

void endgrent(void)
{
    setgrent();
}

struct group *getgrent(void)
{
    struct micros_posix_group_fields fields;

    if (!ppg_ensure_gr_buf()) {
        errno = ENOMEM;
        return NULL;
    }
    if (ppg_gr_fp == NULL) {
        int saved_errno = errno;

        if (ppg_gr_fallback_done) {
            return NULL;
        }
        ppg_gr_fp = fopen("/etc/group", "r");
        if (ppg_gr_fp == NULL) {
            int open_err = errno;

            ppg_gr_fallback_done = true;
            if (open_err != ENOENT) {
                return NULL;
            }
            errno = saved_errno;
            if (
                micros_posix_parse_group_line(
                    ppg_fallback_group, ppg_static_gr_buf, PPG_STATIC_BUF_SIZE, &fields
                ) != 0
            ) {
                return NULL;
            }
            ppg_copy_gr(&ppg_static_gr, &fields);
            return &ppg_static_gr;
        }
    }
    {
        char *line = NULL;
        size_t cap = 0;
        bool truncated = false;
        int r;

        while ((r = ppg_read_line(ppg_gr_fp, &line, &cap, &truncated)) > 0) {
            if (truncated) {
                continue;
            }
            if (
                micros_posix_parse_group_line(
                    line, ppg_static_gr_buf, PPG_STATIC_BUF_SIZE, &fields
                ) == 0
            ) {
                free(line);
                ppg_copy_gr(&ppg_static_gr, &fields);
                return &ppg_static_gr;
            }
        }
        free(line);
        if (r < 0) {
            errno = ferror(ppg_gr_fp) ? EIO : ENOMEM;
        }
        return NULL;
    }
}

static char ppg_static_login[LOGIN_NAME_MAX];

int getlogin_r(char *name, size_t namesize)
{
    struct passwd pw;
    struct passwd *res = NULL;
    char pwbuf[256];
    char *heap_buf = NULL;
    const char *src = NULL;
    size_t len;
    int rc;

    if (name == NULL) {
        return EINVAL;
    }
    rc = getpwuid_r(getuid(), &pw, pwbuf, sizeof(pwbuf), &res);
    if (rc == ERANGE) {
        heap_buf = (char *)malloc(PPG_MAX_LINE);
        if (heap_buf == NULL) {
            return ENOMEM;
        }
        rc = getpwuid_r(getuid(), &pw, heap_buf, PPG_MAX_LINE, &res);
    }
    if (rc == 0 && res != NULL && res->pw_name != NULL && res->pw_name[0] != '\0') {
        src = res->pw_name;
    } else {
        const char *env_login = getenv("LOGNAME");

        if (env_login != NULL && env_login[0] != '\0') {
            src = env_login;
        }
    }
    if (src == NULL) {
        free(heap_buf);
        return ENOENT;
    }
    len = strlen(src);
    if (len + 1U > namesize) {
        free(heap_buf);
        return ERANGE;
    }
    memcpy(name, src, len + 1U);
    free(heap_buf);
    return 0;
}

char *getlogin(void)
{
    int rc = getlogin_r(ppg_static_login, sizeof(ppg_static_login));

    if (rc != 0) {
        errno = rc;
        return NULL;
    }
    return ppg_static_login;
}

#endif
