#ifndef _MICROS_POSIX_SYS_SEM_H
#define _MICROS_POSIX_SYS_SEM_H

#include <stddef.h>
#include <sys/ipc.h>
#include <sys/types.h>

#define SEM_UNDO 010000

#define GETNCNT 11
#define GETPID 12
#define GETVAL 13
#define GETALL 14
#define GETZCNT 15
#define SETVAL 16
#define SETALL 17

struct semid_ds {
    struct ipc_perm sem_perm;
    unsigned short sem_nsems;
    time_t sem_otime;
    time_t sem_ctime;
};

struct sembuf {
    unsigned short sem_num;
    short sem_op;
    short sem_flg;
};

int semctl(int semid, int semnum, int cmd, ...);
int semget(key_t key, int nsems, int semflg);
int semop(int semid, struct sembuf *sops, size_t nsops);

#endif
