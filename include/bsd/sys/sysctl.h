#ifndef _MICROS_BSD_SYS_SYSCTL_H
#define _MICROS_BSD_SYS_SYSCTL_H

#include <stddef.h>
#include <sys/types.h>

/* Top-level MIB identifiers (NetBSD / MINIX compatible) */
#define CTL_KERN 1
#define CTL_VM 2
#define CTL_NET 4
#define CTL_HW 6
#define CTL_MACHDEP 7
#define CTL_USER 8
#define CTL_MINIX 10

/* CTL_KERN identifiers */
#define KERN_OSTYPE 1
#define KERN_OSRELEASE 2
#define KERN_OSREV 3
#define KERN_VERSION 4
#define KERN_MAXVNODES 5
#define KERN_MAXPROC 6
#define KERN_MAXFILES 7
#define KERN_HOSTNAME 10
#define KERN_BOOTTIME 21

/* CTL_VM identifiers */
#define VM_SWAP_TOTAL 1
#define VM_RECLAIM_LIMIT 2
#define VM_MEM_TOTAL 3
#define VM_MEM_FREE 4
#define VM_ASLR 5

/* CTL_HW identifiers (preserve HW_MACHINE_ARCH == 2 ABI) */
#define HW_MACHINE 1
#define HW_MACHINE_ARCH 2
#define HW_NCPU 3
#define HW_PAGESIZE 7
#define HW_MODEL 8
#define HW_PHYSMEM64 9
#define HW_USERMEM64 10

/* CTL_USER identifiers */
#define USER_CS_PATH 1
#define USER_POSIX2_VERSION 2

/* CTL_MINIX identifiers */
#define MINIX_RS_SERVICES 1
#define MINIX_DEBUG_LEVEL 2
#define MINIX_MIB_QUERIES 3
#define MINIX_MIB_UPDATES 4
#define MINIX_MIB_LU_TRANSFERS 5

int sysctl(
    const int *name,
    unsigned int namelen,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
);

int sysctlbyname(
    const char *sname,
    void *oldp,
    size_t *oldlenp,
    const void *newp,
    size_t newlen
);

int sysctlnametomib(
    const char *sname,
    int *name,
    size_t *namelenp
);

#endif
