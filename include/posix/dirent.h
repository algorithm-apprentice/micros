#ifndef _MICROS_POSIX_DIRENT_H
#define _MICROS_POSIX_DIRENT_H

#include <sys/types.h>

#define DT_UNKNOWN 0
#define DT_FIFO 1
#define DT_CHR 2
#define DT_DIR 4
#define DT_BLK 6
#define DT_REG 8
#define DT_LNK 10
#define DT_SOCK 12

struct dirent {
    ino_t d_ino;
    unsigned char d_type;
    uint16_t d_namlen;
    char d_name[256];
};

struct posix_dent {
    ino_t d_ino;
    reclen_t d_reclen;
    unsigned char d_type;
    char d_name[];
};

typedef struct __micros_dir DIR;

DIR *opendir(const char *name);
DIR *fdopendir(int fd);
struct dirent *readdir(DIR *dirp);
void rewinddir(DIR *dirp);
int closedir(DIR *dirp);
int dirfd(DIR *dirp);
ssize_t posix_getdents(int fildes, void *buf, size_t nbyte, int flags);
int alphasort(const struct dirent **d1, const struct dirent **d2);
int scandir(
    const char *dir,
    struct dirent ***namelist,
    int (*sel)(const struct dirent *),
    int (*compar)(const struct dirent **, const struct dirent **)
);

#endif
