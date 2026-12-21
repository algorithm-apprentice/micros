#ifndef _MICROS_POSIX_SYS_TYPES_H
#define _MICROS_POSIX_SYS_TYPES_H

#include <stddef.h>
#include <stdint.h>

typedef int64_t ssize_t;
typedef int64_t off_t;
typedef int64_t pid_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint32_t id_t;
typedef int32_t key_t;
typedef uint32_t mode_t;
typedef uint64_t ino_t;
typedef uint16_t reclen_t;
typedef uint64_t dev_t;
typedef uint32_t nlink_t;
typedef int64_t blksize_t;
typedef int64_t blkcnt_t;
typedef uint64_t fsblkcnt_t;
typedef uint64_t fsfilcnt_t;
typedef int64_t time_t;
typedef int64_t suseconds_t;
typedef int64_t clock_t;
typedef int32_t clockid_t;
typedef int32_t timer_t;
typedef uint32_t useconds_t;
typedef uintptr_t pthread_t;

typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int64_t quad_t;
typedef uint64_t u_quad_t;

#ifndef major
#define major(x) ((int32_t)(((uint64_t)(x) >> 8) & 0xffU))
#define minor(x) ((int32_t)((uint64_t)(x) & 0xffU))
#define makedev(x, y) ((dev_t)((((uint64_t)(x) & 0xffU) << 8) | ((uint64_t)(y) & 0xffU)))
#endif

typedef struct __micros_pthread_attr {
    int __detachstate;
    size_t __stacksize;
    size_t __guardsize;
    void *__stackaddr;
} pthread_attr_t;

#endif
