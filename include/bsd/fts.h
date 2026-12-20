#ifndef _MICROS_BSD_FTS_H
#define _MICROS_BSD_FTS_H

#include <stddef.h>
#include <sys/cdefs.h>
#include <sys/stat.h>
#include <sys/types.h>

/* fts_open() option flags */
#define FTS_COMFOLLOW 0x0001
#define FTS_LOGICAL   0x0002
#define FTS_NOCHDIR   0x0004
#define FTS_NOSTAT    0x0008
#define FTS_PHYSICAL  0x0010
#define FTS_SEEDOT    0x0020
#define FTS_XDEV      0x0040
#define FTS_WHITEOUT  0x0080
#define FTS_OPTIONMASK 0x00ff

/* fts_children() flags */
#define FTS_NAMEONLY  0x0100

/* FTSENT fts_info values */
#define FTS_D         1
#define FTS_DC        2
#define FTS_DEFAULT   3
#define FTS_DNR       4
#define FTS_DOT       5
#define FTS_DP        6
#define FTS_ERR       7
#define FTS_F         8
#define FTS_INIT      9
#define FTS_NS        10
#define FTS_NSOK      11
#define FTS_SL        12
#define FTS_SLNONE    13
#define FTS_W         14

/* FTSENT fts_flags values */
#define FTS_DONTCHDIR 0x01
#define FTS_SYMFOLLOW 0x02

/* fts_set() instruction values */
#define FTS_AGAIN     1
#define FTS_FOLLOW    2
#define FTS_NOINSTR   3
#define FTS_SKIP      4

#define FTS_ROOTPARENTLEVEL (-1)
#define FTS_ROOTLEVEL       0

typedef struct _ftsent {
    struct _ftsent *fts_cycle;
    struct _ftsent *fts_parent;
    struct _ftsent *fts_link;
    long fts_number;
    void *fts_pointer;
    char *fts_accpath;
    char *fts_path;
    int fts_errno;
    int fts_symfd;
    size_t fts_pathlen;
    size_t fts_namelen;
    ino_t fts_ino;
    dev_t fts_dev;
    nlink_t fts_nlink;
    short fts_level;
    unsigned short fts_info;
    unsigned short fts_flags;
    unsigned short fts_instr;
    struct stat *fts_statp;
    char fts_name[1];
} FTSENT;

typedef struct _fts FTS;

__BEGIN_DECLS

FTS *fts_open(
    char *const *path_argv,
    int options,
    int (*compar)(const FTSENT **, const FTSENT **)
);
FTSENT *fts_read(FTS *ftsp);
FTSENT *fts_children(FTS *ftsp, int instr);
int fts_set(FTS *ftsp, FTSENT *f, int instr);
int fts_close(FTS *ftsp);

__END_DECLS

#endif
