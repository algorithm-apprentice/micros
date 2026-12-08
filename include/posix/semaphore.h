#ifndef _MICROS_POSIX_SEMAPHORE_H
#define _MICROS_POSIX_SEMAPHORE_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

typedef struct {
    uint32_t __data[8];
} sem_t;

#define SEM_FAILED ((sem_t *)0)

int sem_init(sem_t *sem, int pshared, unsigned int value);
int sem_destroy(sem_t *sem);
sem_t *sem_open(const char *name, int oflag, ...);
int sem_close(sem_t *sem);
int sem_unlink(const char *name);
int sem_wait(sem_t *sem);
int sem_trywait(sem_t *sem);
int sem_timedwait(sem_t *restrict sem, const struct timespec *restrict abstime);
int sem_clockwait(
    sem_t *restrict sem,
    clockid_t clock_id,
    const struct timespec *restrict abstime
);
int sem_post(sem_t *sem);
int sem_getvalue(sem_t *restrict sem, int *restrict sval);

#endif
