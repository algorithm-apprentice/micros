#ifndef _MICROS_BSD_SYS_SYSCTL_H
#define _MICROS_BSD_SYS_SYSCTL_H

#include <stddef.h>
#include <sys/types.h>

#define CTL_KERN 1
#define CTL_VM 2
#define CTL_HW 6
#define CTL_USER 8

#define HW_MACHINE_ARCH 2
#define USER_CS_PATH 1

int sysctl(
    const int *name,
    unsigned int namelen,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
);

#endif
