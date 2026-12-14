#ifndef _MICROS_POSIX_SCHED_H
#define _MICROS_POSIX_SCHED_H

#define CLONE_NEWNS  0x00020000
#define CLONE_NEWUTS 0x04000000
#define CLONE_NEWPID 0x20000000

int sched_yield(void);
int unshare(int flags);
int setns(int ns_id, int nstype);

#endif
