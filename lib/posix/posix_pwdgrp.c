#include "lib/posix/posix_sysdb_core.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MICROS_HOST_TEST
#include <grp.h>
#include <pwd.h>
#endif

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

int micros_posix_parse_passwd_line(
    const char *line,
    char *buffer,
    size_t bufsize,
    struct micros_posix_passwd_fields *out
)
{
    const char *fstart[7];
    size_t flen[7];
    size_t len;
    size_t pos = 0;
    size_t needed;
    uint32_t uid = 0;
    uint32_t gid = 0;
    char *dst;

    if (line == NULL || buffer == NULL || out == NULL) {
        return EINVAL;
    }
    len = ppg_trim_eol(line);
    if (len == 0 || line[0] == '#') {
        return EINVAL;
    }
    for (int f = 0; f < 7; ++f) {
        size_t start = pos;

        while (pos < len && line[pos] != ':') {
            ++pos;
        }
        fstart[f] = line + start;
        flen[f] = pos - start;
        if (f < 6) {
            if (pos >= len || line[pos] != ':') {
                return EINVAL;
            }
            ++pos;
        } else if (pos != len) {
            return EINVAL;
        }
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
    size_t len;
    size_t pos = 0;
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
    len = ppg_trim_eol(line);
    if (len == 0 || line[0] == '#') {
        return EINVAL;
    }
    for (int f = 0; f < 4; ++f) {
        size_t start = pos;

        while (pos < len && line[pos] != ':') {
            ++pos;
        }
        fstart[f] = line + start;
        flen[f] = pos - start;
        if (f < 3) {
            if (pos >= len || line[pos] != ':') {
                return EINVAL;
            }
            ++pos;
        } else if (pos != len) {
            return EINVAL;
        }
    }
    if (flen[0] == 0 || !ppg_parse_u32(fstart[2], flen[2], &gid)) {
        return EINVAL;
    }
    /* Count non-empty comma-separated members. */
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
    if (pad + ptr_bytes + str_bytes > bufsize) {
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

#ifndef MICROS_HOST_TEST

static const char ppg_fallback_passwd[] = "root:x:0:0:root:/:/bin/sh";
static const char ppg_fallback_group[] = "root:x:0:root";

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

static bool ppg_read_line(FILE *fp, char *line, size_t cap)
{
    if (fgets(line, (int)cap, fp) == NULL) {
        return false;
    }
    if (strchr(line, '\n') == NULL && !feof(fp)) {
        int ch;

        while ((ch = fgetc(fp)) != EOF && ch != '\n') {
            /* Drain remainder of overlong line. */
        }
    }
    return true;
}

static bool ppg_passwd_matches(
    const struct micros_posix_passwd_fields *fields,
    bool by_name,
    const char *name,
    uid_t uid
)
{
    return by_name ? (strcmp(fields->pw_name, name) == 0) : ((uid_t)fields->pw_uid == uid);
}

static bool ppg_group_matches(
    const struct micros_posix_group_fields *fields,
    bool by_name,
    const char *name,
    gid_t gid
)
{
    return by_name ? (strcmp(fields->gr_name, name) == 0) : ((gid_t)fields->gr_gid == gid);
}

static int ppg_lookup_passwd(
    bool by_name,
    const char *name,
    uid_t uid,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    FILE *fp;
    struct micros_posix_passwd_fields fields;
    char *scratch;

    if (pwd == NULL || buffer == NULL || result == NULL || (by_name && name == NULL)) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    scratch = (char *)malloc(512);
    if (scratch == NULL) {
        return ENOMEM;
    }
    fp = fopen("/etc/passwd", "r");
    if (fp == NULL) {
        int open_err = errno;

        if (open_err != ENOENT) {
            free(scratch);
            return open_err;
        }
        if (
            micros_posix_parse_passwd_line(ppg_fallback_passwd, scratch, 512, &fields) == 0
            && ppg_passwd_matches(&fields, by_name, name, uid)
        ) {
            int rc = micros_posix_parse_passwd_line(ppg_fallback_passwd, buffer, bufsize, &fields);

            free(scratch);
            if (rc != 0) {
                return rc;
            }
            ppg_copy_pw(pwd, &fields);
            *result = pwd;
            return 0;
        }
        free(scratch);
        return 0;
    }
    {
        char *line = (char *)malloc(512);
        int err = 0;

        if (line == NULL) {
            free(scratch);
            (void)fclose(fp);
            return ENOMEM;
        }
        while (ppg_read_line(fp, line, 512)) {
            if (
                micros_posix_parse_passwd_line(line, scratch, 512, &fields) == 0
                && ppg_passwd_matches(&fields, by_name, name, uid)
            ) {
                int rc = micros_posix_parse_passwd_line(line, buffer, bufsize, &fields);

                if (rc != 0) {
                    err = rc;
                } else {
                    ppg_copy_pw(pwd, &fields);
                    *result = pwd;
                }
                break;
            }
        }
        free(line);
        free(scratch);
        (void)fclose(fp);
        return err;
    }
}

static int ppg_lookup_group(
    bool by_name,
    const char *name,
    gid_t gid,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
)
{
    FILE *fp;
    struct micros_posix_group_fields fields;
    char *scratch;

    if (grp == NULL || buffer == NULL || result == NULL || (by_name && name == NULL)) {
        if (result != NULL) *result = NULL;
        return EINVAL;
    }
    *result = NULL;
    scratch = (char *)malloc(512);
    if (scratch == NULL) {
        return ENOMEM;
    }
    fp = fopen("/etc/group", "r");
    if (fp == NULL) {
        int open_err = errno;

        if (open_err != ENOENT) {
            free(scratch);
            return open_err;
        }
        if (
            micros_posix_parse_group_line(ppg_fallback_group, scratch, 512, &fields) == 0
            && ppg_group_matches(&fields, by_name, name, gid)
        ) {
            int rc = micros_posix_parse_group_line(ppg_fallback_group, buffer, bufsize, &fields);

            free(scratch);
            if (rc != 0) {
                return rc;
            }
            ppg_copy_gr(grp, &fields);
            *result = grp;
            return 0;
        }
        free(scratch);
        return 0;
    }
    {
        char *line = (char *)malloc(512);
        int err = 0;

        if (line == NULL) {
            free(scratch);
            (void)fclose(fp);
            return ENOMEM;
        }
        while (ppg_read_line(fp, line, 512)) {
            if (
                micros_posix_parse_group_line(line, scratch, 512, &fields) == 0
                && ppg_group_matches(&fields, by_name, name, gid)
            ) {
                int rc = micros_posix_parse_group_line(line, buffer, bufsize, &fields);

                if (rc != 0) {
                    err = rc;
                } else {
                    ppg_copy_gr(grp, &fields);
                    *result = grp;
                }
                break;
            }
        }
        free(line);
        free(scratch);
        (void)fclose(fp);
        return err;
    }
}

int getpwnam_r(
    const char *name,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    return ppg_lookup_passwd(true, name, 0, pwd, buffer, bufsize, result);
}

int getpwuid_r(
    uid_t uid,
    struct passwd *pwd,
    char *buffer,
    size_t bufsize,
    struct passwd **result
)
{
    return ppg_lookup_passwd(false, NULL, uid, pwd, buffer, bufsize, result);
}

int getgrnam_r(
    const char *name,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
)
{
    return ppg_lookup_group(true, name, 0, grp, buffer, bufsize, result);
}

int getgrgid_r(
    gid_t gid,
    struct group *grp,
    char *buffer,
    size_t bufsize,
    struct group **result
)
{
    return ppg_lookup_group(false, NULL, gid, grp, buffer, bufsize, result);
}

static struct passwd ppg_static_pw;
static char *ppg_static_pw_buf;
static FILE *ppg_pw_fp;
static bool ppg_pw_fallback_done;

static struct group ppg_static_gr;
static char *ppg_static_gr_buf;
static FILE *ppg_gr_fp;
static bool ppg_gr_fallback_done;

static bool ppg_ensure_pw_buf(void)
{
    if (ppg_static_pw_buf == NULL) {
        ppg_static_pw_buf = (char *)malloc(512);
    }
    return ppg_static_pw_buf != NULL;
}

static bool ppg_ensure_gr_buf(void)
{
    if (ppg_static_gr_buf == NULL) {
        ppg_static_gr_buf = (char *)malloc(512);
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
    err = getpwnam_r(name, &ppg_static_pw, ppg_static_pw_buf, 512, &res);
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
    err = getpwuid_r(uid, &ppg_static_pw, ppg_static_pw_buf, 512, &res);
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
        if (ppg_pw_fallback_done) {
            return NULL;
        }
        ppg_pw_fp = fopen("/etc/passwd", "r");
        if (ppg_pw_fp == NULL) {
            ppg_pw_fallback_done = true;
            if (errno != ENOENT) {
                return NULL;
            }
            if (micros_posix_parse_passwd_line(ppg_fallback_passwd, ppg_static_pw_buf, 512, &fields) != 0) {
                return NULL;
            }
            ppg_copy_pw(&ppg_static_pw, &fields);
            return &ppg_static_pw;
        }
    }
    {
        char *line = (char *)malloc(512);

        if (line == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        while (ppg_read_line(ppg_pw_fp, line, 512)) {
            if (micros_posix_parse_passwd_line(line, ppg_static_pw_buf, 512, &fields) == 0) {
                free(line);
                ppg_copy_pw(&ppg_static_pw, &fields);
                return &ppg_static_pw;
            }
        }
        free(line);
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
    err = getgrnam_r(name, &ppg_static_gr, ppg_static_gr_buf, 512, &res);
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
    err = getgrgid_r(gid, &ppg_static_gr, ppg_static_gr_buf, 512, &res);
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
        if (ppg_gr_fallback_done) {
            return NULL;
        }
        ppg_gr_fp = fopen("/etc/group", "r");
        if (ppg_gr_fp == NULL) {
            ppg_gr_fallback_done = true;
            if (errno != ENOENT) {
                return NULL;
            }
            if (micros_posix_parse_group_line(ppg_fallback_group, ppg_static_gr_buf, 512, &fields) != 0) {
                return NULL;
            }
            ppg_copy_gr(&ppg_static_gr, &fields);
            return &ppg_static_gr;
        }
    }
    {
        char *line = (char *)malloc(512);

        if (line == NULL) {
            errno = ENOMEM;
            return NULL;
        }
        while (ppg_read_line(ppg_gr_fp, line, 512)) {
            if (micros_posix_parse_group_line(line, ppg_static_gr_buf, 512, &fields) == 0) {
                free(line);
                ppg_copy_gr(&ppg_static_gr, &fields);
                return &ppg_static_gr;
            }
        }
        free(line);
        return NULL;
    }
}

#endif
