#include "lib/posix/posix_ndbm_core.h"

#include <errno.h>
#include <fcntl.h>
#include <ndbm.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct __micros_dbm {
    struct micros_ndbm_db core;
    int dir_fd;
    int pag_fd;
};

static int ndbm_read_all_fd(int fd, uint8_t **buf_out, size_t *len_out)
{
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz < 0 || (uint64_t)sz > (uint64_t)MICROS_NDBM_MAX_BYTES) {
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        return -1;
    }
    size_t want = (size_t)sz;
    if (want == 0U) {
        *buf_out = NULL;
        *len_out = 0U;
        return 0;
    }
    uint8_t *buf = (uint8_t *)malloc(want);
    if (buf == NULL) {
        errno = ENOMEM;
        return -1;
    }
    size_t off = 0U;
    while (off < want) {
        ssize_t got = read(fd, buf + off, want - off);
        if (got < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return -1;
        }
        if (got == 0) {
            break;
        }
        off += (size_t)got;
    }
    *buf_out = buf;
    *len_out = off;
    return 0;
}

static int ndbm_write_all_fd(int fd, const uint8_t *buf, size_t len)
{
    if (lseek(fd, 0, SEEK_SET) < 0 || ftruncate(fd, 0) < 0) {
        return -1;
    }
    size_t off = 0U;
    while (off < len) {
        ssize_t put = write(fd, buf + off, len - off);
        if (put < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (put == 0) {
            errno = EIO;
            return -1;
        }
        off += (size_t)put;
    }
    return 0;
}

static int ndbm_flush(DBM *db)
{
    if (db == NULL || db->core.read_only || !db->core.dirty) {
        return 0;
    }
    uint8_t *dir_b = NULL;
    uint8_t *pag_b = NULL;
    size_t dir_l = 0U;
    size_t pag_l = 0U;
    if (micros_ndbm_serialize(&db->core, &dir_b, &dir_l, &pag_b, &pag_l) < 0) {
        db->core.err_flag = 1;
        errno = ENOMEM;
        return -1;
    }
    int rc = 0;
    if (ndbm_write_all_fd(db->pag_fd, pag_b, pag_l) < 0
        || ndbm_write_all_fd(db->dir_fd, dir_b, dir_l) < 0) {
        db->core.err_flag = 1;
        rc = -1;
    } else {
        db->core.dirty = false;
    }
    free(dir_b);
    free(pag_b);
    return rc;
}

DBM *dbm_open(const char *file, int open_flags, mode_t file_mode)
{
    if (file == NULL || file[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }
    size_t flen = strlen(file);
    char *dir_path = (char *)malloc(flen + 5U);
    char *pag_path = (char *)malloc(flen + 5U);
    if (dir_path == NULL || pag_path == NULL) {
        free(dir_path);
        free(pag_path);
        errno = ENOMEM;
        return NULL;
    }
    memcpy(dir_path, file, flen);
    memcpy(dir_path + flen, ".dir", 5U);
    memcpy(pag_path, file, flen);
    memcpy(pag_path + flen, ".pag", 5U);

    int acc = open_flags & O_ACCMODE;
    bool read_only = (acc == O_RDONLY);
    int real_flags = open_flags;
    if (acc == O_WRONLY) {
        real_flags = (open_flags & ~O_ACCMODE) | O_RDWR;
    }

    int dfd = open(dir_path, real_flags, file_mode);
    int pfd = (dfd >= 0) ? open(pag_path, real_flags, file_mode) : -1;
    int saved_err = errno;
    if (dfd >= 0 && pfd < 0 && (open_flags & O_CREAT) != 0 && (open_flags & O_EXCL) != 0) {
        (void)unlink(dir_path);
    }
    free(dir_path);
    free(pag_path);
    if (dfd < 0 || pfd < 0) {
        if (dfd >= 0) (void)close(dfd);
        if (pfd >= 0) (void)close(pfd);
        errno = saved_err;
        return NULL;
    }

    DBM *db = (DBM *)calloc(1U, sizeof(*db));
    if (db == NULL) {
        (void)close(dfd);
        (void)close(pfd);
        errno = ENOMEM;
        return NULL;
    }
    micros_ndbm_init(&db->core, read_only);
    db->dir_fd = dfd;
    db->pag_fd = pfd;

    uint8_t *dir_b = NULL;
    uint8_t *pag_b = NULL;
    size_t dir_l = 0U;
    size_t pag_l = 0U;
    if (ndbm_read_all_fd(dfd, &dir_b, &dir_l) < 0
        || ndbm_read_all_fd(pfd, &pag_b, &pag_l) < 0
        || micros_ndbm_deserialize(&db->core, dir_b, dir_l, pag_b, pag_l) < 0) {
        free(dir_b);
        free(pag_b);
        micros_ndbm_destroy(&db->core);
        (void)close(dfd);
        (void)close(pfd);
        free(db);
        errno = EINVAL;
        return NULL;
    }
    free(dir_b);
    free(pag_b);
    return db;
}

void dbm_close(DBM *db)
{
    if (db == NULL) {
        return;
    }
    (void)ndbm_flush(db);
    if (db->dir_fd >= 0) (void)close(db->dir_fd);
    if (db->pag_fd >= 0) (void)close(db->pag_fd);
    micros_ndbm_destroy(&db->core);
    free(db);
}

datum dbm_fetch(DBM *db, datum key)
{
    datum out = {NULL, 0U};
    if (db == NULL) {
        return out;
    }
    size_t vlen = 0U;
    const uint8_t *vp = micros_ndbm_fetch(&db->core, (const uint8_t *)key.dptr, key.dsize, &vlen);
    if (vp != NULL) {
        out.dptr = (void *)vp;
        out.dsize = vlen;
    }
    return out;
}

int dbm_store(DBM *db, datum key, datum content, int store_mode)
{
    if (db == NULL) {
        errno = EINVAL;
        return -1;
    }
    int rc = micros_ndbm_store(
        &db->core,
        (const uint8_t *)key.dptr,
        key.dsize,
        (const uint8_t *)content.dptr,
        content.dsize,
        store_mode
    );
    if (rc == 0 && ndbm_flush(db) < 0) {
        return -1;
    }
    return rc;
}

int dbm_delete(DBM *db, datum key)
{
    if (db == NULL) {
        errno = EINVAL;
        return -1;
    }
    int rc = micros_ndbm_delete(&db->core, (const uint8_t *)key.dptr, key.dsize);
    if (rc == 0 && ndbm_flush(db) < 0) {
        return -1;
    }
    return rc;
}

datum dbm_firstkey(DBM *db)
{
    datum out = {NULL, 0U};
    if (db == NULL) {
        return out;
    }
    size_t klen = 0U;
    const uint8_t *kp = micros_ndbm_firstkey(&db->core, &klen);
    if (kp != NULL) {
        out.dptr = (void *)kp;
        out.dsize = klen;
    }
    return out;
}

datum dbm_nextkey(DBM *db)
{
    datum out = {NULL, 0U};
    if (db == NULL) {
        return out;
    }
    size_t klen = 0U;
    const uint8_t *kp = micros_ndbm_nextkey(&db->core, &klen);
    if (kp != NULL) {
        out.dptr = (void *)kp;
        out.dsize = klen;
    }
    return out;
}

int dbm_error(DBM *db)
{
    return db != NULL ? db->core.err_flag : 1;
}

int dbm_clearerr(DBM *db)
{
    if (db != NULL) {
        db->core.err_flag = 0;
    }
    return 0;
}
