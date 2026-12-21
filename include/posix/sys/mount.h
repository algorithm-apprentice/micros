#ifndef _MICROS_POSIX_SYS_MOUNT_H
#define _MICROS_POSIX_SYS_MOUNT_H

#include <sys/statvfs.h>

#define MS_RDONLY  0x0001UL
#define MS_NOSUID  0x0002UL
#define MS_NODEV   0x0004UL
#define MS_NOEXEC  0x0008UL
#define MS_REMOUNT 0x0020UL
#define MS_BIND    0x1000UL

#define MNT_FORCE  0x0001
#define MNT_DETACH 0x0002

int mount(
    const char *source,
    const char *target,
    const char *filesystemtype,
    unsigned long mountflags,
    const void *data
);

int umount(const char *target);
int umount2(const char *target, int flags);

#endif
