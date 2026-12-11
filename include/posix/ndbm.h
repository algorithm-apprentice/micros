#ifndef _MICROS_POSIX_NDBM_H
#define _MICROS_POSIX_NDBM_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    void *dptr;
    size_t dsize;
} datum;

typedef struct __micros_dbm DBM;

#define DBM_INSERT 0
#define DBM_REPLACE 1

DBM *dbm_open(const char *file, int open_flags, mode_t file_mode);
void dbm_close(DBM *db);
datum dbm_fetch(DBM *db, datum key);
int dbm_store(DBM *db, datum key, datum content, int store_mode);
int dbm_delete(DBM *db, datum key);
datum dbm_firstkey(DBM *db);
datum dbm_nextkey(DBM *db);
int dbm_error(DBM *db);
int dbm_clearerr(DBM *db);

#endif
