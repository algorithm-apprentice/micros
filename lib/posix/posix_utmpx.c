#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <utmpx.h>

static int utx_fd = -1;
static off_t utx_pos;
static bool utx_has_last;
static off_t utx_last_pos;
static struct utmpx utx_buf;

static const char *utx_db_path(void)
{
    const char *env = getenv("MICROS_UTMPX_PATH");

    if (env != NULL && env[0] != '\0') {
        return env;
    }
    return "/tmp/utmpx";
}

static int utx_ensure_open(bool for_write)
{
    const char *path = utx_db_path();

    if (utx_fd >= 0) {
        if (!for_write) {
            return utx_fd;
        }
        int fl = fcntl(utx_fd, F_GETFL);

        if (fl >= 0 && ((fl & O_ACCMODE) == O_RDWR || (fl & O_ACCMODE) == O_WRONLY)) {
            return utx_fd;
        }
        (void)close(utx_fd);
        utx_fd = -1;
    }
    if (for_write) {
        utx_fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    } else {
        utx_fd = open(path, O_RDONLY | O_CLOEXEC);
    }
    return utx_fd;
}

static void utx_lock(int fd, bool write_lock)
{
    struct flock fl;

    memset(&fl, 0, sizeof(fl));
    fl.l_type = write_lock ? F_WRLCK : F_RDLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    while (fcntl(fd, F_SETLKW, &fl) < 0 && errno == EINTR) {
    }
}

static void utx_unlock(int fd)
{
    struct flock fl;

    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    (void)fcntl(fd, F_SETLK, &fl);
}

static bool utx_read_at(int fd, off_t offset, struct utmpx *out)
{
    uint8_t *dst = (uint8_t *)out;
    size_t got = 0U;

    while (got < sizeof(*out)) {
        ssize_t n = pread(fd, dst + got, sizeof(*out) - got, offset + (off_t)got);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static bool utx_write_at(int fd, off_t offset, const struct utmpx *rec)
{
    const uint8_t *src = (const uint8_t *)rec;
    size_t put = 0U;

    while (put < sizeof(*rec)) {
        ssize_t n = pwrite(fd, src + put, sizeof(*rec) - put, offset + (off_t)put);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        put += (size_t)n;
    }
    return true;
}

static bool utx_is_process_type(short t)
{
    return t == INIT_PROCESS || t == LOGIN_PROCESS || t == USER_PROCESS || t == DEAD_PROCESS;
}

static bool utx_matches_id(const struct utmpx *cand, const struct utmpx *query)
{
    if (
        query->ut_type == BOOT_TIME
        || query->ut_type == OLD_TIME
        || query->ut_type == NEW_TIME
    ) {
        return cand->ut_type == query->ut_type;
    }
    if (utx_is_process_type(query->ut_type)) {
        return utx_is_process_type(cand->ut_type)
            && strncmp(cand->ut_id, query->ut_id, sizeof(cand->ut_id)) == 0;
    }
    return false;
}

void setutxent(void)
{
    utx_pos = 0;
    utx_has_last = false;
    utx_last_pos = 0;
}

void endutxent(void)
{
    if (utx_fd >= 0) {
        (void)close(utx_fd);
        utx_fd = -1;
    }
    utx_pos = 0;
    utx_has_last = false;
    utx_last_pos = 0;
}

struct utmpx *getutxent(void)
{
    struct utmpx rec;
    int fd = utx_ensure_open(false);

    if (fd < 0) {
        utx_has_last = false;
        return NULL;
    }
    utx_lock(fd, false);
    if (!utx_read_at(fd, utx_pos, &rec)) {
        utx_unlock(fd);
        utx_has_last = false;
        return NULL;
    }
    utx_unlock(fd);
    utx_last_pos = utx_pos;
    utx_has_last = true;
    utx_pos += (off_t)sizeof(rec);
    utx_buf = rec;
    return &utx_buf;
}

struct utmpx *getutxid(const struct utmpx *id)
{
    struct utmpx rec;
    int fd;

    if (id == NULL) {
        utx_has_last = false;
        errno = EINVAL;
        return NULL;
    }
    if (
        id->ut_type != BOOT_TIME
        && id->ut_type != OLD_TIME
        && id->ut_type != NEW_TIME
        && !utx_is_process_type(id->ut_type)
    ) {
        utx_has_last = false;
        return NULL;
    }
    fd = utx_ensure_open(false);
    if (fd < 0) {
        utx_has_last = false;
        return NULL;
    }
    utx_lock(fd, false);
    for (;;) {
        if (!utx_read_at(fd, utx_pos, &rec)) {
            utx_unlock(fd);
            utx_has_last = false;
            return NULL;
        }
        off_t cur_off = utx_pos;
        utx_pos += (off_t)sizeof(rec);
        if (utx_matches_id(&rec, id)) {
            utx_unlock(fd);
            utx_last_pos = cur_off;
            utx_has_last = true;
            utx_buf = rec;
            return &utx_buf;
        }
    }
}

struct utmpx *getutxline(const struct utmpx *line)
{
    struct utmpx rec;
    int fd;

    if (line == NULL) {
        utx_has_last = false;
        errno = EINVAL;
        return NULL;
    }
    fd = utx_ensure_open(false);
    if (fd < 0) {
        utx_has_last = false;
        return NULL;
    }
    utx_lock(fd, false);
    for (;;) {
        if (!utx_read_at(fd, utx_pos, &rec)) {
            utx_unlock(fd);
            utx_has_last = false;
            return NULL;
        }
        off_t cur_off = utx_pos;
        utx_pos += (off_t)sizeof(rec);
        if (
            (rec.ut_type == LOGIN_PROCESS || rec.ut_type == USER_PROCESS)
            && strncmp(rec.ut_line, line->ut_line, sizeof(rec.ut_line)) == 0
        ) {
            utx_unlock(fd);
            utx_last_pos = cur_off;
            utx_has_last = true;
            utx_buf = rec;
            return &utx_buf;
        }
    }
}

struct utmpx *pututxline(const struct utmpx *utmpx)
{
    struct utmpx rec;
    off_t target_off = 0;
    bool found = false;
    int fd;

    if (utmpx == NULL) {
        errno = EINVAL;
        return NULL;
    }
    fd = utx_ensure_open(true);
    if (fd < 0) {
        return NULL;
    }
    utx_lock(fd, true);
    if (utx_has_last && utx_read_at(fd, utx_last_pos, &rec) && utx_matches_id(&rec, utmpx)) {
        target_off = utx_last_pos;
        found = true;
    } else {
        off_t scan = utx_pos;

        while (utx_read_at(fd, scan, &rec)) {
            if (utx_matches_id(&rec, utmpx)) {
                target_off = scan;
                found = true;
                break;
            }
            scan += (off_t)sizeof(rec);
        }
        if (!found) {
            off_t end = lseek(fd, 0, SEEK_END);

            if (end < 0) {
                int save = errno;

                utx_unlock(fd);
                errno = save;
                return NULL;
            }
            target_off = end - (end % (off_t)sizeof(rec));
        }
    }
    if (!utx_write_at(fd, target_off, utmpx)) {
        int save = errno;

        utx_unlock(fd);
        errno = save;
        return NULL;
    }
    utx_unlock(fd);
    utx_last_pos = target_off;
    utx_has_last = true;
    utx_pos = target_off + (off_t)sizeof(*utmpx);
    utx_buf = *utmpx;
    return &utx_buf;
}
