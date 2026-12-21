#ifndef _MICROS_POSIX_SYS_STATVFS_H
#define _MICROS_POSIX_SYS_STATVFS_H

#include <sys/types.h>

#define ST_RDONLY 0x0001UL
#define ST_NOSUID 0x0002UL
#define ST_NODEV  0x0004UL
#define ST_NOEXEC 0x0008UL
#define ST_LOCAL  0x1000UL

#define MNT_RDONLY ST_RDONLY
#define MNT_NOSUID ST_NOSUID
#define MNT_NODEV  ST_NODEV
#define MNT_NOEXEC ST_NOEXEC
#define MNT_LOCAL  ST_LOCAL
#define MNT_IGNORE 0x00100000UL
#define MNT_WAIT   1
#define MNT_NOWAIT 2

#define VFS_NAMELEN 32
#define VFS_MNAMELEN 128
#define MNAMELEN VFS_MNAMELEN

struct statvfs {
    unsigned long f_bsize;
    unsigned long f_frsize;
    fsblkcnt_t f_blocks;
    fsblkcnt_t f_bfree;
    fsblkcnt_t f_bavail;
    fsfilcnt_t f_files;
    fsfilcnt_t f_ffree;
    fsfilcnt_t f_favail;
    unsigned long f_fsid;
    unsigned long f_flag;
    unsigned long f_namemax;
    unsigned long f_iosize;
    fsblkcnt_t f_bresvd;
    fsfilcnt_t f_fresvd;
    uint64_t f_syncwrites;
    uint64_t f_asyncwrites;
    uid_t f_owner;
    char f_fstypename[VFS_NAMELEN];
    char f_mntonname[VFS_MNAMELEN];
    char f_mntfromname[VFS_MNAMELEN];
    char f_mntfromlabel[VFS_NAMELEN];
};

int statvfs(const char *restrict path, struct statvfs *restrict buf);
int fstatvfs(int fildes, struct statvfs *buf);
int getmntinfo(struct statvfs **mntbufp, int flags);

#endif
