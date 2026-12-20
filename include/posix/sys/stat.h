#ifndef _MICROS_POSIX_SYS_STAT_H
#define _MICROS_POSIX_SYS_STAT_H

#include <sys/types.h>
#include <time.h>

#define S_IFMT 0170000U
#define S_IFIFO 0010000U
#define S_IFCHR 0020000U
#define S_IFDIR 0040000U
#define S_IFBLK 0060000U
#define S_IFREG 0100000U
#define S_IFLNK 0120000U
#define S_IFSOCK 0140000U
#define S_IFWHT 0160000U

#define S_ISFIFO(m) (((m) & S_IFMT) == S_IFIFO)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISBLK(m) (((m) & S_IFMT) == S_IFBLK)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)
#define S_ISWHT(m) (((m) & S_IFMT) == S_IFWHT)

#define S_TYPEISMQ(buf) ((void)(buf), 0)
#define S_TYPEISSEM(buf) ((void)(buf), 0)
#define S_TYPEISSHM(buf) ((void)(buf), 0)

#define S_ISUID 04000U
#define S_ISGID 02000U
#define S_ISVTX 01000U

#define S_IRWXU 00700U
#define S_IRUSR 00400U
#define S_IWUSR 00200U
#define S_IXUSR 00100U
#define S_IRWXG 00070U
#define S_IRGRP 00040U
#define S_IWGRP 00020U
#define S_IXGRP 00010U
#define S_IRWXO 00007U
#define S_IROTH 00004U
#define S_IWOTH 00002U
#define S_IXOTH 00001U

#define DEFFILEMODE (S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH)
#define ACCESSPERMS (S_IRWXU | S_IRWXG | S_IRWXO)
#define ALLPERMS (S_ISUID | S_ISGID | S_ISVTX | S_IRWXU | S_IRWXG | S_IRWXO)

struct stat {
    dev_t st_dev;
    ino_t st_ino;
    mode_t st_mode;
    nlink_t st_nlink;
    uid_t st_uid;
    gid_t st_gid;
    dev_t st_rdev;
    off_t st_size;
    blksize_t st_blksize;
    blkcnt_t st_blocks;
    struct timespec st_atim;
    struct timespec st_mtim;
    struct timespec st_ctim;
};

#define st_atime st_atim.tv_sec
#define st_mtime st_mtim.tv_sec
#define st_ctime st_ctim.tv_sec
#define st_atimespec st_atim
#define st_mtimespec st_mtim
#define st_ctimespec st_ctim

#define UTIME_NOW ((1L << 30) - 1L)
#define UTIME_OMIT ((1L << 30) - 2L)

int stat(const char *restrict path, struct stat *restrict buf);
int lstat(const char *restrict path, struct stat *restrict buf);
int fstat(int fd, struct stat *buf);
int fstatat(int fd, const char *restrict path, struct stat *restrict buf, int flag);
int chmod(const char *path, mode_t mode);
int lchmod(const char *path, mode_t mode);
int fchmod(int fd, mode_t mode);
int fchmodat(int fd, const char *path, mode_t mode, int flag);
mode_t umask(mode_t mask);
int mkdir(const char *path, mode_t mode);
int mkdirat(int fd, const char *path, mode_t mode);
int mkfifo(const char *path, mode_t mode);
int mkfifoat(int fd, const char *path, mode_t mode);
int utimensat(int fd, const char *path, const struct timespec times[2], int flag);
int futimens(int fd, const struct timespec times[2]);

#endif
