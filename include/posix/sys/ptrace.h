#ifndef _MICROS_POSIX_SYS_PTRACE_H
#define _MICROS_POSIX_SYS_PTRACE_H

#include <stdint.h>
#include <sys/types.h>

#define PTRACE_TRACEME 0
#define PTRACE_ATTACH 1
#define PTRACE_DETACH 2
#define PTRACE_CONT 3
#define PTRACE_KILL 4
#define PTRACE_PEEKDATA 5
#define PTRACE_PEEKTEXT 6
#define PTRACE_POKEDATA 7
#define PTRACE_POKETEXT 8
#define PTRACE_GETREGS 9
#define PTRACE_SETREGS 10
#define PTRACE_SYSCALL 11
#define PTRACE_SETOPTIONS 12
#define PTRACE_GETEVENTMSG 13

#define PTRACE_O_TRACESYSGOOD 0x00000001

#define PTRACE_SYSCALL_INFO_NONE 0
#define PTRACE_SYSCALL_INFO_ENTRY 1
#define PTRACE_SYSCALL_INFO_EXIT 2

struct ptrace_regs {
    uint64_t ra;
    uint64_t sp;
    uint64_t gp;
    uint64_t tp;
    uint64_t t0;
    uint64_t t1;
    uint64_t t2;
    uint64_t s0;
    uint64_t s1;
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
    uint64_t a4;
    uint64_t a5;
    uint64_t a6;
    uint64_t a7;
    uint64_t s2;
    uint64_t s3;
    uint64_t s4;
    uint64_t s5;
    uint64_t s6;
    uint64_t s7;
    uint64_t s8;
    uint64_t s9;
    uint64_t s10;
    uint64_t s11;
    uint64_t t3;
    uint64_t t4;
    uint64_t t5;
    uint64_t t6;
    uint64_t sstatus;
    uint64_t sepc;
};

long ptrace(int request, pid_t pid, void *addr, void *data);

#endif
