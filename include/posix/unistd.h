#ifndef _MICROS_POSIX_UNISTD_H
#define _MICROS_POSIX_UNISTD_H

#include <stddef.h>
#include <sys/types.h>

#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

extern char **environ;
extern char *optarg;
extern int optind;
extern int opterr;
extern int optopt;
extern int optreset;

#define POSIX_CLOSE_RESTART 0

ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int close(int fd);
int posix_close(int fildes, int flag);
off_t lseek(int fd, off_t offset, int whence);
int dup(int oldfd);
int dup2(int oldfd, int newfd);
int dup3(int oldfd, int newfd, int flags);
int pipe(int pipefd[2]);
int pipe2(int pipefd[2], int flags);
int fsync(int fd);
int fdatasync(int fd);
void sync(void);

int unlink(const char *pathname);
int unlinkat(int fd, const char *path, int flag);
int rmdir(const char *pathname);
int link(const char *oldpath, const char *newpath);
int linkat(int fd1, const char *path1, int fd2, const char *path2, int flag);
int symlink(const char *target, const char *linkpath);
int symlinkat(const char *path1, int fd, const char *path2);
ssize_t readlink(const char *restrict path, char *restrict buf, size_t bufsize);
ssize_t readlinkat(int fd, const char *restrict path, char *restrict buf, size_t bufsize);
int truncate(const char *path, off_t length);
int ftruncate(int fd, off_t length);
int chdir(const char *path);
int fchdir(int fd);
int chroot(const char *path);
char *getcwd(char *buf, size_t size);
int access(const char *pathname, int mode);
int faccessat(int fd, const char *path, int amode, int flag);
int chown(const char *pathname, uid_t owner, gid_t group);
int lchown(const char *pathname, uid_t owner, gid_t group);
int fchown(int fd, uid_t owner, gid_t group);
int fchownat(int fd, const char *path, uid_t owner, gid_t group, int flag);
int isatty(int fd);
char *ttyname(int fd);
int ttyname_r(int fd, char *name, size_t size);

#ifndef _POSIX_VDISABLE
#define _POSIX_VDISABLE 0
#endif

pid_t fork(void);
pid_t _Fork(void);
_Noreturn void _exit(int status);
int execve(const char *pathname, char *const argv[], char *const envp[]);
int fexecve(int fd, char *const argv[], char *const envp[]);
int execv(const char *pathname, char *const argv[]);
int execvp(const char *file, char *const argv[]);
int execl(const char *pathname, const char *arg, ...);
int execlp(const char *file, const char *arg, ...);
int execle(const char *pathname, const char *arg, ...);

pid_t getpid(void);
pid_t getppid(void);
int setpgid(pid_t pid, pid_t pgid);
pid_t getpgid(pid_t pid);
pid_t getpgrp(void);
pid_t setsid(void);
pid_t getsid(pid_t pid);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t pgrp);

uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int setuid(uid_t uid);
int seteuid(uid_t euid);
int setreuid(uid_t ruid, uid_t euid);
int getresuid(uid_t *ruid, uid_t *euid, uid_t *suid);
int setresuid(uid_t ruid, uid_t euid, uid_t suid);
int setgid(gid_t gid);
int setegid(gid_t egid);
int setregid(gid_t rgid, gid_t egid);
int getresgid(gid_t *rgid, gid_t *egid, gid_t *sgid);
int setresgid(gid_t rgid, gid_t egid, gid_t sgid);
int getgroups(int size, gid_t list[]);
int setgroups(size_t size, const gid_t *list);
char *getlogin(void);
int getlogin_r(char *name, size_t namesize);

unsigned int sleep(unsigned int seconds);
int usleep(useconds_t usec);
unsigned int alarm(unsigned int seconds);
int pause(void);
int nice(int incr);

int getopt(int argc, char *const argv[], const char *optstring);
pid_t vfork(void);
void *setmode(const char *mode_str);
mode_t getmode(const void *set, mode_t mode);
void strmode(mode_t mode, char *bp);
int undelete(const char *path);

#define _POSIX_VERSION 202405L
#define _POSIX2_VERSION 202405L
#define _POSIX_JOB_CONTROL 1
#define _POSIX_SAVED_IDS 1
#define _POSIX_THREADS 202405L
#define _POSIX_THREAD_ATTR_STACKADDR 202405L
#define _POSIX_THREAD_ATTR_STACKSIZE 202405L
#define _POSIX_THREAD_PROCESS_SHARED 202405L
#define _POSIX_TIMERS 202405L
#define _POSIX_MONOTONIC_CLOCK 202405L
#define _POSIX_CLOCK_SELECTION 202405L
#define _POSIX_TIMEOUTS 202405L
#define _POSIX_MAPPED_FILES 202405L
#define _POSIX_MEMORY_PROTECTION 202405L
#define _POSIX_SHARED_MEMORY_OBJECTS 202405L
#define _POSIX_SEMAPHORES 202405L
#define _POSIX_MESSAGE_PASSING 202405L
#define _POSIX_FSYNC 202405L
#define _POSIX_BARRIERS 202405L
#define _POSIX_SPIN_LOCKS 202405L
#define _POSIX_READER_WRITER_LOCKS 202405L
#define _POSIX_REGEXP 1
#define _POSIX_SHELL 1
#define _POSIX_REALTIME_SIGNALS 202405L
#define _POSIX_ASYNCHRONOUS_IO 202405L
#define _POSIX_THREAD_SAFE_FUNCTIONS 202405L
#define _POSIX_CPUTIME 202405L
#define _POSIX_THREAD_CPUTIME 202405L
#define _POSIX_SYNCHRONIZED_IO 202405L
#define _POSIX_SPAWN 202405L
#define _POSIX_MEMLOCK 202405L
#define _POSIX_MEMLOCK_RANGE 202405L
#define _POSIX_V8_LP64_OFF64 1
#define _POSIX_V8_LPBIG_OFFBIG 1

/* IEEE Std 1003.1-2024 X/Open System Interfaces (XSI, ADR-0217). */
#define _XOPEN_VERSION 800
#define _XOPEN_UNIX 1
#define _XOPEN_CRYPT 1
#define _XOPEN_SHM 1

/* Runtime-determined POSIX.1-2024 optional groups queried via sysconf() (ADR-0255). */
#define _POSIX_RAW_SOCKETS 0
#define _POSIX_IPV6 0

/* Explicitly unclaimed optional groups (ADR-0188, ADR-0211). */
#define _POSIX_PRIORITIZED_IO (-1)
#define _POSIX_TYPED_MEMORY_OBJECTS (-1)
#define _POSIX_V8_ILP32_OFF32 (-1)
#define _POSIX_V8_ILP32_OFFBIG (-1)

#define _SC_ARG_MAX 1
#define _SC_CHILD_MAX 2
#define _SC_CLK_TCK 3
#define _SC_NGROUPS_MAX 4
#define _SC_OPEN_MAX 5
#define _SC_PAGESIZE 6
#define _SC_PAGE_SIZE _SC_PAGESIZE
#define _SC_VERSION 7
#define _SC_NPROCESSORS_CONF 8
#define _SC_NPROCESSORS_ONLN 9
#define _SC_LINE_MAX 10
#define _SC_LOGIN_NAME_MAX 11
#define _SC_GETPW_R_SIZE_MAX 12
#define _SC_GETGR_R_SIZE_MAX 13
#define _SC_HOST_NAME_MAX 14
#define _SC_RE_DUP_MAX 15
#define _SC_JOB_CONTROL 16
#define _SC_SAVED_IDS 17
#define _SC_THREADS 18
#define _SC_THREAD_SAFE_FUNCTIONS 19
#define _SC_THREAD_ATTR_STACKADDR 20
#define _SC_THREAD_ATTR_STACKSIZE 21
#define _SC_THREAD_PROCESS_SHARED 22
#define _SC_TIMERS 23
#define _SC_MONOTONIC_CLOCK 24
#define _SC_CPUTIME 25
#define _SC_THREAD_CPUTIME 26
#define _SC_CLOCK_SELECTION 27
#define _SC_TIMEOUTS 28
#define _SC_MAPPED_FILES 29
#define _SC_MEMORY_PROTECTION 30
#define _SC_SHARED_MEMORY_OBJECTS 31
#define _SC_SEMAPHORES 32
#define _SC_MESSAGE_PASSING 33
#define _SC_FSYNC 34
#define _SC_BARRIERS 35
#define _SC_SPIN_LOCKS 36
#define _SC_READER_WRITER_LOCKS 37
#define _SC_REGEXP 38
#define _SC_SHELL 39
#define _SC_2_VERSION 40
#define _SC_REALTIME_SIGNALS 41
#define _SC_ASYNCHRONOUS_IO 42
#define _SC_PRIORITIZED_IO 43
#define _SC_SYNCHRONIZED_IO 44
#define _SC_RAW_SOCKETS 45
#define _SC_IPV6 46
#define _SC_SPAWN 47
#define _SC_MEMLOCK 48
#define _SC_TYPED_MEMORY_OBJECTS 49
#define _SC_RTSIG_MAX 50
#define _SC_SIGQUEUE_MAX 51
#define _SC_AIO_LISTIO_MAX 52
#define _SC_AIO_MAX 53
#define _SC_AIO_PRIO_DELTA_MAX 54
#define _SC_SEM_NSEMS_MAX 55
#define _SC_SEM_VALUE_MAX 56
#define _SC_MQ_OPEN_MAX 57
#define _SC_MQ_PRIO_MAX 58
#define _SC_THREAD_KEYS_MAX 59
#define _SC_THREAD_THREADS_MAX 60
#define _SC_THREAD_DESTRUCTOR_ITERATIONS 61
#define _SC_THREAD_STACK_MIN 62
#define _SC_STREAM_MAX 63
#define _SC_ATEXIT_MAX 64
#define _SC_TIMER_MAX 65
#define _SC_DELAYTIMER_MAX 66
#define _SC_TTY_NAME_MAX 67
#define _SC_TZNAME_MAX 68
#define _SC_V8_ILP32_OFF32 69
#define _SC_V8_ILP32_OFFBIG 70
#define _SC_V8_LP64_OFF64 71
#define _SC_V8_LPBIG_OFFBIG 72
#define _SC_MEMLOCK_RANGE 73
#define _SC_XOPEN_VERSION 74
#define _SC_XOPEN_UNIX 75
#define _SC_XOPEN_CRYPT 76
#define _SC_XOPEN_SHM 77
#define _SC_BC_BASE_MAX 78
#define _SC_BC_DIM_MAX 79
#define _SC_BC_SCALE_MAX 80
#define _SC_BC_STRING_MAX 81
#define _SC_COLL_WEIGHTS_MAX 82
#define _SC_EXPR_NEST_MAX 83
#define _SC_2_C_BIND 84
#define _SC_2_C_DEV 85
#define _SC_2_CHAR_TERM 86
#define _SC_2_FORT_DEV 87
#define _SC_2_FORT_RUN 88
#define _SC_2_LOCALEDEF 89
#define _SC_2_SW_DEV 90
#define _SC_2_UPE 91
#define _SC_PRIORITY_SCHEDULING 92
#define _SC_IOV_MAX 93

#define F_ULOCK 0
#define F_LOCK  1
#define F_TLOCK 2
#define F_TEST  3

#define _PC_LINK_MAX 1
#define _PC_MAX_CANON 2
#define _PC_MAX_INPUT 3
#define _PC_NAME_MAX 4
#define _PC_PATH_MAX 5
#define _PC_PIPE_BUF 6
#define _PC_CHOWN_RESTRICTED 7
#define _PC_NO_TRUNC 8
#define _PC_VDISABLE 9
#define _PC_SYNC_IO 10
#define _PC_FILESIZEBITS 11

#define _CS_PATH 1
#define _CS_POSIX_V8_ILP32_OFF32_CFLAGS 2
#define _CS_POSIX_V8_ILP32_OFF32_LDFLAGS 3
#define _CS_POSIX_V8_ILP32_OFF32_LIBS 4
#define _CS_POSIX_V8_ILP32_OFFBIG_CFLAGS 5
#define _CS_POSIX_V8_ILP32_OFFBIG_LDFLAGS 6
#define _CS_POSIX_V8_ILP32_OFFBIG_LIBS 7
#define _CS_POSIX_V8_LP64_OFF64_CFLAGS 8
#define _CS_POSIX_V8_LP64_OFF64_LDFLAGS 9
#define _CS_POSIX_V8_LP64_OFF64_LIBS 10
#define _CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS 11
#define _CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS 12
#define _CS_POSIX_V8_LPBIG_OFFBIG_LIBS 13
#define _CS_POSIX_V8_THREADS_CFLAGS 14
#define _CS_POSIX_V8_THREADS_LDFLAGS 15
#define _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS 16
#define _CS_V8_ENV 17

long sysconf(int name);
long pathconf(const char *path, int name);
long fpathconf(int fd, int name);
size_t confstr(int name, char *buf, size_t len);
int gethostname(char *name, size_t namelen);
int sethostname(const char *name, size_t len);
int getentropy(void *buffer, size_t length);
long gethostid(void);
pid_t setpgrp(void);
int lockf(int fildes, int function, off_t size);
void swab(const void *restrict src, void *restrict dest, ssize_t nbytes);
char *crypt(const char *key, const char *salt);
int issetugid(void);
int getpagesize(void);
int fchroot(int fd);
char *flags_to_string(unsigned long flags, const char *def);
int string_to_flags(char **stringp, unsigned long *setp, unsigned long *clrp);

#endif
