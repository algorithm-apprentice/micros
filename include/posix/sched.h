#ifndef _MICROS_POSIX_SCHED_H
#define _MICROS_POSIX_SCHED_H

#include <stddef.h>
#include <sys/types.h>

#define CLONE_NEWNS  0x00020000
#define CLONE_NEWUTS 0x04000000
#define CLONE_NEWPID 0x20000000
#define CLONE_NEWNET 0x40000000

#define CPU_SETSIZE 64

typedef struct {
    unsigned long __bits[1];
} cpu_set_t;

#define CPU_ZERO(set)       do { (set)->__bits[0] = 0UL; } while (0)
#define CPU_SET(cpu, set)   do { if ((unsigned int)(cpu) < 64U) (set)->__bits[0] |= (1UL << (unsigned int)(cpu)); } while (0)
#define CPU_CLR(cpu, set)   do { if ((unsigned int)(cpu) < 64U) (set)->__bits[0] &= ~(1UL << (unsigned int)(cpu)); } while (0)
#define CPU_ISSET(cpu, set) (((unsigned int)(cpu) < 64U) && (((set)->__bits[0] & (1UL << (unsigned int)(cpu))) != 0UL))

static __inline__ int __micros_cpu_count(const cpu_set_t *set)
{
    unsigned long v = set->__bits[0];
    int c = 0;

    while (v != 0UL) {
        c += (int)(v & 1UL);
        v >>= 1;
    }
    return c;
}
#define CPU_COUNT(set) __micros_cpu_count(set)

int sched_yield(void);
int sched_getcpu(void);
int sched_setaffinity(pid_t pid, size_t cpusetsize, const cpu_set_t *mask);
int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t *mask);
int unshare(int flags);
int setns(int ns_id, int nstype);

#endif
