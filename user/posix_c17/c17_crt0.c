#include <arpa/inet.h>
#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/blkdev.h>
#include <sys/cgroup.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/sandbox.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define C17_BIN_MAGIC "MICROS_C17_BIN01"
#define C17_BIN_VERSION UINT32_C(1)
#define C17_PAGE_SIZE UINT64_C(4096)

/*
 * Writable anchor in .data patched by /bin/c17 when packaging an executable.
 * Volatile prevents constant folding so the patched payload_va/payload_size
 * are always read from memory at runtime.
 */
struct c17_crt0_anchor {
    char magic[16];
    uint64_t payload_va;
    uint64_t payload_size;
};

static volatile struct c17_crt0_anchor c17_anchor = {
    .magic = "MICROS_C17_ANCH",
    .payload_va = 0U,
    .payload_size = 0U,
};

static FILE *c17_rt_stdin(void) { return stdin; }
static FILE *c17_rt_stdout(void) { return stdout; }
static FILE *c17_rt_stderr(void) { return stderr; }
static int *c17_rt_errno(void) { return &errno; }

/* Standard RV64 LP64 soft-float compiler-rt / libgcc ABI helpers */
extern double __adddf3(double, double);
extern double __subdf3(double, double);
extern double __muldf3(double, double);
extern double __divdf3(double, double);
extern double __negdf2(double);
extern int __eqdf2(double, double);
extern int __nedf2(double, double);
extern int __ltdf2(double, double);
extern int __ledf2(double, double);
extern int __gtdf2(double, double);
extern int __gedf2(double, double);
extern int __unorddf2(double, double);
extern int32_t __fixdfsi(double);
extern int64_t __fixdfdi(double);
extern uint32_t __fixunsdfsi(double);
extern uint64_t __fixunsdfdi(double);
extern double __floatsidf(int32_t);
extern double __floatdidf(int64_t);
extern double __floatunsidf(uint32_t);
extern double __floatundidf(uint64_t);
extern float __addsf3(float, float);
extern float __subsf3(float, float);
extern float __mulsf3(float, float);
extern float __divsf3(float, float);
extern float __negsf2(float);
extern int __eqsf2(float, float);
extern int __nesf2(float, float);
extern int __ltsf2(float, float);
extern int __lesf2(float, float);
extern int __gtsf2(float, float);
extern int __gesf2(float, float);
extern int __unordsf2(float, float);
extern int32_t __fixsfsi(float);
extern int64_t __fixsfdi(float);
extern uint32_t __fixunssfsi(float);
extern uint64_t __fixunssfdi(float);
extern float __floatsisf(int32_t);
extern float __floatdisf(int64_t);
extern float __floatunsisf(uint32_t);
extern float __floatundisf(uint64_t);
extern double __extendsfdf2(float);
extern float __truncdfsf2(double);

static const struct micros_dl_host_export c17_exports[] = {
    /* stdio & real /usr/include data/runtime ABI symbols */
    {"__c17_stdin", (uintptr_t)c17_rt_stdin},
    {"__c17_stdout", (uintptr_t)c17_rt_stdout},
    {"__c17_stderr", (uintptr_t)c17_rt_stderr},
    {"__c17_errno", (uintptr_t)c17_rt_errno},
    {"stdin", (uintptr_t)&stdin},
    {"stdout", (uintptr_t)&stdout},
    {"stderr", (uintptr_t)&stderr},
    {"environ", (uintptr_t)&environ},
    {"optarg", (uintptr_t)&optarg},
    {"optind", (uintptr_t)&optind},
    {"opterr", (uintptr_t)&opterr},
    {"optopt", (uintptr_t)&optopt},
    {"__micros_errno_location", (uintptr_t)__micros_errno_location},
    {"__micros_assert_fail", (uintptr_t)__micros_assert_fail},
    {"dprintf", (uintptr_t)dprintf},
    {"fdopen", (uintptr_t)fdopen},
    {"freopen", (uintptr_t)freopen},
    {"setvbuf", (uintptr_t)setvbuf},
    {"getline", (uintptr_t)getline},
    {"printf", (uintptr_t)printf},
    {"fprintf", (uintptr_t)fprintf},
    {"sprintf", (uintptr_t)sprintf},
    {"snprintf", (uintptr_t)snprintf},
    {"vprintf", (uintptr_t)vprintf},
    {"vfprintf", (uintptr_t)vfprintf},
    {"vsnprintf", (uintptr_t)vsnprintf},
    {"puts", (uintptr_t)puts},
    {"fputs", (uintptr_t)fputs},
    {"putchar", (uintptr_t)putchar},
    {"fputc", (uintptr_t)fputc},
    {"getchar", (uintptr_t)getchar},
    {"fgetc", (uintptr_t)fgetc},
    {"ungetc", (uintptr_t)ungetc},
    {"fgets", (uintptr_t)fgets},
    {"fopen", (uintptr_t)fopen},
    {"fclose", (uintptr_t)fclose},
    {"fread", (uintptr_t)fread},
    {"fwrite", (uintptr_t)fwrite},
    {"fseek", (uintptr_t)fseek},
    {"ftell", (uintptr_t)ftell},
    {"rewind", (uintptr_t)rewind},
    {"fflush", (uintptr_t)fflush},
    {"feof", (uintptr_t)feof},
    {"ferror", (uintptr_t)ferror},
    {"clearerr", (uintptr_t)clearerr},
    {"fileno", (uintptr_t)fileno},
    {"perror", (uintptr_t)perror},
    {"remove", (uintptr_t)remove},
    {"rename", (uintptr_t)rename},
    {"sscanf", (uintptr_t)sscanf},
    {"fscanf", (uintptr_t)fscanf},
    {"scanf", (uintptr_t)scanf},
    {"popen", (uintptr_t)popen},
    {"pclose", (uintptr_t)pclose},

    /* stdlib */
    {"malloc", (uintptr_t)malloc},
    {"calloc", (uintptr_t)calloc},
    {"realloc", (uintptr_t)realloc},
    {"free", (uintptr_t)free},
    {"atoi", (uintptr_t)atoi},
    {"atol", (uintptr_t)atol},
    {"atoll", (uintptr_t)atoll},
    {"strtol", (uintptr_t)strtol},
    {"strtoul", (uintptr_t)strtoul},
    {"strtoll", (uintptr_t)strtoll},
    {"strtoull", (uintptr_t)strtoull},
    {"strtod", (uintptr_t)strtod},
    {"strtof", (uintptr_t)strtof},
    {"atof", (uintptr_t)atof},
    {"abs", (uintptr_t)abs},
    {"labs", (uintptr_t)labs},
    {"qsort", (uintptr_t)qsort},
    {"bsearch", (uintptr_t)bsearch},
    {"rand", (uintptr_t)rand},
    {"srand", (uintptr_t)srand},
    {"exit", (uintptr_t)exit},
    {"_exit", (uintptr_t)_exit},
    {"abort", (uintptr_t)abort},
    {"getenv", (uintptr_t)getenv},
    {"setenv", (uintptr_t)setenv},
    {"unsetenv", (uintptr_t)unsetenv},
    {"system", (uintptr_t)system},
    {"div", (uintptr_t)div},
    {"ldiv", (uintptr_t)ldiv},
    {"lldiv", (uintptr_t)lldiv},
    {"imaxdiv", (uintptr_t)imaxdiv},

    /* string */
    {"memcpy", (uintptr_t)memcpy},
    {"memmove", (uintptr_t)memmove},
    {"memset", (uintptr_t)memset},
    {"memcmp", (uintptr_t)memcmp},
    {"memchr", (uintptr_t)memchr},
    {"strlen", (uintptr_t)strlen},
    {"strnlen", (uintptr_t)strnlen},
    {"strcmp", (uintptr_t)strcmp},
    {"strncmp", (uintptr_t)strncmp},
    {"strcpy", (uintptr_t)strcpy},
    {"strncpy", (uintptr_t)strncpy},
    {"strcat", (uintptr_t)strcat},
    {"strncat", (uintptr_t)strncat},
    {"strchr", (uintptr_t)strchr},
    {"strrchr", (uintptr_t)strrchr},
    {"strstr", (uintptr_t)strstr},
    {"strspn", (uintptr_t)strspn},
    {"strcspn", (uintptr_t)strcspn},
    {"strpbrk", (uintptr_t)strpbrk},
    {"strtok", (uintptr_t)strtok},
    {"strdup", (uintptr_t)strdup},
    {"strndup", (uintptr_t)strndup},
    {"strerror", (uintptr_t)strerror},
    {"strcasecmp", (uintptr_t)strcasecmp},
    {"strncasecmp", (uintptr_t)strncasecmp},

    /* ctype */
    {"isalpha", (uintptr_t)isalpha},
    {"isdigit", (uintptr_t)isdigit},
    {"isalnum", (uintptr_t)isalnum},
    {"isspace", (uintptr_t)isspace},
    {"isupper", (uintptr_t)isupper},
    {"islower", (uintptr_t)islower},
    {"isxdigit", (uintptr_t)isxdigit},
    {"isprint", (uintptr_t)isprint},
    {"ispunct", (uintptr_t)ispunct},
    {"iscntrl", (uintptr_t)iscntrl},
    {"toupper", (uintptr_t)toupper},
    {"tolower", (uintptr_t)tolower},

    /* POSIX unistd / fcntl / stat / wait / dirent / time / signal / mman */
    {"open", (uintptr_t)open},
    {"close", (uintptr_t)close},
    {"read", (uintptr_t)read},
    {"write", (uintptr_t)write},
    {"pread", (uintptr_t)pread},
    {"pwrite", (uintptr_t)pwrite},
    {"lseek", (uintptr_t)lseek},
    {"dup", (uintptr_t)dup},
    {"dup2", (uintptr_t)dup2},
    {"pipe", (uintptr_t)pipe},
    {"unlink", (uintptr_t)unlink},
    {"rmdir", (uintptr_t)rmdir},
    {"mkdir", (uintptr_t)mkdir},
    {"chdir", (uintptr_t)chdir},
    {"chroot", (uintptr_t)chroot},
    {"mount", (uintptr_t)mount},
    {"umount", (uintptr_t)umount},
    {"umount2", (uintptr_t)umount2},
    {"swapon", (uintptr_t)swapon},
    {"swapoff", (uintptr_t)swapoff},
    {"micros_loop_attach", (uintptr_t)micros_loop_attach},
    {"micros_loop_detach", (uintptr_t)micros_loop_detach},
    {"micros_loop_find_free", (uintptr_t)micros_loop_find_free},
    {"micros_loop_status", (uintptr_t)micros_loop_status},
    {"micros_crypt_open", (uintptr_t)micros_crypt_open},
    {"micros_crypt_close", (uintptr_t)micros_crypt_close},
    {"micros_crypt_status", (uintptr_t)micros_crypt_status},
    {"getcwd", (uintptr_t)getcwd},
    {"access", (uintptr_t)access},
    {"chmod", (uintptr_t)chmod},
    {"stat", (uintptr_t)stat},
    {"lstat", (uintptr_t)lstat},
    {"fstat", (uintptr_t)fstat},
    {"fork", (uintptr_t)fork},
    {"execv", (uintptr_t)execv},
    {"execvp", (uintptr_t)execvp},
    {"execve", (uintptr_t)execve},
    {"wait", (uintptr_t)wait},
    {"waitpid", (uintptr_t)waitpid},
    {"getpid", (uintptr_t)getpid},
    {"getppid", (uintptr_t)getppid},
    {"getuid", (uintptr_t)getuid},
    {"getgid", (uintptr_t)getgid},
    {"isatty", (uintptr_t)isatty},
    {"sleep", (uintptr_t)sleep},
    {"time", (uintptr_t)time},
    {"clock_gettime", (uintptr_t)clock_gettime},
    {"gettimeofday", (uintptr_t)gettimeofday},
    {"kill", (uintptr_t)kill},
    {"signal", (uintptr_t)signal},
    {"raise", (uintptr_t)raise},
    {"opendir", (uintptr_t)opendir},
    {"readdir", (uintptr_t)readdir},
    {"closedir", (uintptr_t)closedir},
    {"mmap", (uintptr_t)mmap},
    {"munmap", (uintptr_t)munmap},
    {"mprotect", (uintptr_t)mprotect},
    {"mlock", (uintptr_t)mlock},
    {"munlock", (uintptr_t)munlock},
    {"mlockall", (uintptr_t)mlockall},
    {"munlockall", (uintptr_t)munlockall},
    {"fcntl", (uintptr_t)fcntl},
    {"ioctl", (uintptr_t)ioctl},
    {"tcgetattr", (uintptr_t)tcgetattr},
    {"tcsetattr", (uintptr_t)tcsetattr},
    {"sigaction", (uintptr_t)sigaction},
    {"sigemptyset", (uintptr_t)sigemptyset},
    {"sigaddset", (uintptr_t)sigaddset},
    {"sigprocmask", (uintptr_t)sigprocmask},
    {"getopt", (uintptr_t)getopt},
    {"usleep", (uintptr_t)usleep},
    {"nanosleep", (uintptr_t)nanosleep},
    {"gmtime_r", (uintptr_t)gmtime_r},
    {"localtime_r", (uintptr_t)localtime_r},
    {"strftime", (uintptr_t)strftime},
    {"ftruncate", (uintptr_t)ftruncate},
    {"truncate", (uintptr_t)truncate},
    {"symlink", (uintptr_t)symlink},
    {"readlink", (uintptr_t)readlink},
    {"realpath", (uintptr_t)realpath},
    {"chown", (uintptr_t)chown},
    {"fchown", (uintptr_t)fchown},
    {"fchmod", (uintptr_t)fchmod},
    {"umask", (uintptr_t)umask},
    {"geteuid", (uintptr_t)geteuid},
    {"getegid", (uintptr_t)getegid},
    {"gethostname", (uintptr_t)gethostname},
    {"sethostname", (uintptr_t)sethostname},
    {"sched_getcpu", (uintptr_t)sched_getcpu},
    {"sched_setaffinity", (uintptr_t)sched_setaffinity},
    {"sched_getaffinity", (uintptr_t)sched_getaffinity},
    {"unshare", (uintptr_t)unshare},
    {"setns", (uintptr_t)setns},
    {"if_nametoindex", (uintptr_t)if_nametoindex},
    {"if_indextoname", (uintptr_t)if_indextoname},
    {"if_nameindex", (uintptr_t)if_nameindex},
    {"if_freenameindex", (uintptr_t)if_freenameindex},
    {"cgroup_create", (uintptr_t)cgroup_create},
    {"cgroup_delete", (uintptr_t)cgroup_delete},
    {"cgroup_set_limit", (uintptr_t)cgroup_set_limit},
    {"cgroup_attach", (uintptr_t)cgroup_attach},
    {"cgroup_stat", (uintptr_t)cgroup_stat},
    {"mkstemp", (uintptr_t)mkstemp},
    {"mkdtemp", (uintptr_t)mkdtemp},
    {"sysinfo", (uintptr_t)sysinfo},
    {"getloadinfo", (uintptr_t)getloadinfo},
    {"setjmp", (uintptr_t)(setjmp)},
    {"longjmp", (uintptr_t)longjmp},

    /* pthread / sockets / regex */
    {"pthread_create", (uintptr_t)pthread_create},
    {"pthread_join", (uintptr_t)pthread_join},
    {"pthread_self", (uintptr_t)pthread_self},
    {"pthread_exit", (uintptr_t)pthread_exit},
    {"sched_yield", (uintptr_t)sched_yield},
    {"pthread_mutex_init", (uintptr_t)pthread_mutex_init},
    {"pthread_mutex_lock", (uintptr_t)pthread_mutex_lock},
    {"pthread_mutex_unlock", (uintptr_t)pthread_mutex_unlock},
    {"pthread_mutex_destroy", (uintptr_t)pthread_mutex_destroy},
    {"pthread_cond_init", (uintptr_t)pthread_cond_init},
    {"pthread_cond_wait", (uintptr_t)pthread_cond_wait},
    {"pthread_cond_signal", (uintptr_t)pthread_cond_signal},
    {"pthread_cond_broadcast", (uintptr_t)pthread_cond_broadcast},
    {"pthread_cond_destroy", (uintptr_t)pthread_cond_destroy},
    {"pthread_barrier_init", (uintptr_t)pthread_barrier_init},
    {"pthread_barrier_wait", (uintptr_t)pthread_barrier_wait},
    {"pthread_barrier_destroy", (uintptr_t)pthread_barrier_destroy},
    {"pthread_rwlock_init", (uintptr_t)pthread_rwlock_init},
    {"pthread_rwlock_rdlock", (uintptr_t)pthread_rwlock_rdlock},
    {"pthread_rwlock_wrlock", (uintptr_t)pthread_rwlock_wrlock},
    {"pthread_rwlock_unlock", (uintptr_t)pthread_rwlock_unlock},
    {"pthread_rwlock_destroy", (uintptr_t)pthread_rwlock_destroy},
    {"socket", (uintptr_t)socket},
    {"bind", (uintptr_t)bind},
    {"listen", (uintptr_t)listen},
    {"accept", (uintptr_t)accept},
    {"connect", (uintptr_t)connect},
    {"send", (uintptr_t)send},
    {"recv", (uintptr_t)recv},
    {"sendto", (uintptr_t)sendto},
    {"recvfrom", (uintptr_t)recvfrom},
    {"shutdown", (uintptr_t)shutdown},
    {"getsockname", (uintptr_t)getsockname},
    {"getpeername", (uintptr_t)getpeername},
    {"getsockopt", (uintptr_t)getsockopt},
    {"setsockopt", (uintptr_t)setsockopt},
    {"htons", (uintptr_t)htons},
    {"htonl", (uintptr_t)htonl},
    {"ntohs", (uintptr_t)ntohs},
    {"ntohl", (uintptr_t)ntohl},
    {"inet_pton", (uintptr_t)inet_pton},
    {"inet_ntop", (uintptr_t)inet_ntop},
    {"poll", (uintptr_t)poll},
    {"getaddrinfo", (uintptr_t)getaddrinfo},
    {"freeaddrinfo", (uintptr_t)freeaddrinfo},
    {"regcomp", (uintptr_t)regcomp},
    {"regexec", (uintptr_t)regexec},
    {"regfree", (uintptr_t)regfree},

    /* dlfcn */
    {"dlopen", (uintptr_t)dlopen},
    {"dlsym", (uintptr_t)dlsym},
    {"dlclose", (uintptr_t)dlclose},
    {"dlerror", (uintptr_t)dlerror},
    {"dladdr", (uintptr_t)dladdr},

    /* IEEE-754 binary32/binary64 soft-float ABI */
    {"__adddf3", (uintptr_t)__adddf3},
    {"__subdf3", (uintptr_t)__subdf3},
    {"__muldf3", (uintptr_t)__muldf3},
    {"__divdf3", (uintptr_t)__divdf3},
    {"__negdf2", (uintptr_t)__negdf2},
    {"__eqdf2", (uintptr_t)__eqdf2},
    {"__nedf2", (uintptr_t)__nedf2},
    {"__ltdf2", (uintptr_t)__ltdf2},
    {"__ledf2", (uintptr_t)__ledf2},
    {"__gtdf2", (uintptr_t)__gtdf2},
    {"__gedf2", (uintptr_t)__gedf2},
    {"__unorddf2", (uintptr_t)__unorddf2},
    {"__fixdfsi", (uintptr_t)__fixdfsi},
    {"__fixdfdi", (uintptr_t)__fixdfdi},
    {"__fixunsdfsi", (uintptr_t)__fixunsdfsi},
    {"__fixunsdfdi", (uintptr_t)__fixunsdfdi},
    {"__floatsidf", (uintptr_t)__floatsidf},
    {"__floatdidf", (uintptr_t)__floatdidf},
    {"__floatunsidf", (uintptr_t)__floatunsidf},
    {"__floatundidf", (uintptr_t)__floatundidf},
    {"__addsf3", (uintptr_t)__addsf3},
    {"__subsf3", (uintptr_t)__subsf3},
    {"__mulsf3", (uintptr_t)__mulsf3},
    {"__divsf3", (uintptr_t)__divsf3},
    {"__negsf2", (uintptr_t)__negsf2},
    {"__eqsf2", (uintptr_t)__eqsf2},
    {"__nesf2", (uintptr_t)__nesf2},
    {"__ltsf2", (uintptr_t)__ltsf2},
    {"__lesf2", (uintptr_t)__lesf2},
    {"__gtsf2", (uintptr_t)__gtsf2},
    {"__gesf2", (uintptr_t)__gesf2},
    {"__unordsf2", (uintptr_t)__unordsf2},
    {"__fixsfsi", (uintptr_t)__fixsfsi},
    {"__fixsfdi", (uintptr_t)__fixsfdi},
    {"__fixunssfsi", (uintptr_t)__fixunssfsi},
    {"__fixunssfdi", (uintptr_t)__fixunssfdi},
    {"__floatsisf", (uintptr_t)__floatsisf},
    {"__floatdisf", (uintptr_t)__floatdisf},
    {"__floatunsisf", (uintptr_t)__floatunsisf},
    {"__floatundisf", (uintptr_t)__floatundisf},
    {"__extendsfdf2", (uintptr_t)__extendsfdf2},
    {"__truncdfsf2", (uintptr_t)__truncdfsf2},

    /* math.h */
    {"__micros_fpclassifyf", (uintptr_t)__micros_fpclassifyf},
    {"__micros_fpclassifyd", (uintptr_t)__micros_fpclassifyd},
    {"__micros_signbitf", (uintptr_t)__micros_signbitf},
    {"__micros_signbitd", (uintptr_t)__micros_signbitd},
    {"fabs", (uintptr_t)fabs},
    {"fabsf", (uintptr_t)fabsf},
    {"copysign", (uintptr_t)copysign},
    {"copysignf", (uintptr_t)copysignf},
    {"ceil", (uintptr_t)ceil},
    {"ceilf", (uintptr_t)ceilf},
    {"floor", (uintptr_t)floor},
    {"floorf", (uintptr_t)floorf},
    {"trunc", (uintptr_t)trunc},
    {"truncf", (uintptr_t)truncf},
    {"round", (uintptr_t)round},
    {"roundf", (uintptr_t)roundf},
    {"fmod", (uintptr_t)fmod},
    {"fmodf", (uintptr_t)fmodf},
    {"fmin", (uintptr_t)fmin},
    {"fminf", (uintptr_t)fminf},
    {"fmax", (uintptr_t)fmax},
    {"fmaxf", (uintptr_t)fmaxf},
    {"fma", (uintptr_t)fma},
    {"fmaf", (uintptr_t)fmaf},
    {"sqrt", (uintptr_t)sqrt},
    {"sqrtf", (uintptr_t)sqrtf},
    {"cbrt", (uintptr_t)cbrt},
    {"cbrtf", (uintptr_t)cbrtf},
    {"hypot", (uintptr_t)hypot},
    {"hypotf", (uintptr_t)hypotf},
    {"pow", (uintptr_t)pow},
    {"powf", (uintptr_t)powf},
    {"exp", (uintptr_t)exp},
    {"expf", (uintptr_t)expf},
    {"exp2", (uintptr_t)exp2},
    {"exp2f", (uintptr_t)exp2f},
    {"expm1", (uintptr_t)expm1},
    {"expm1f", (uintptr_t)expm1f},
    {"log", (uintptr_t)log},
    {"logf", (uintptr_t)logf},
    {"log2", (uintptr_t)log2},
    {"log2f", (uintptr_t)log2f},
    {"log10", (uintptr_t)log10},
    {"log10f", (uintptr_t)log10f},
    {"log1p", (uintptr_t)log1p},
    {"log1pf", (uintptr_t)log1pf},
    {"sin", (uintptr_t)sin},
    {"sinf", (uintptr_t)sinf},
    {"cos", (uintptr_t)cos},
    {"cosf", (uintptr_t)cosf},
    {"tan", (uintptr_t)tan},
    {"tanf", (uintptr_t)tanf},
    {"asin", (uintptr_t)asin},
    {"asinf", (uintptr_t)asinf},
    {"acos", (uintptr_t)acos},
    {"acosf", (uintptr_t)acosf},
    {"atan", (uintptr_t)atan},
    {"atanf", (uintptr_t)atanf},
    {"atan2", (uintptr_t)atan2},
    {"atan2f", (uintptr_t)atan2f},
    {"sinh", (uintptr_t)sinh},
    {"sinhf", (uintptr_t)sinhf},
    {"cosh", (uintptr_t)cosh},
    {"coshf", (uintptr_t)coshf},
    {"tanh", (uintptr_t)tanh},
    {"tanhf", (uintptr_t)tanhf},
    {"ldexp", (uintptr_t)ldexp},
    {"ldexpf", (uintptr_t)ldexpf},
    {"frexp", (uintptr_t)frexp},
    {"frexpf", (uintptr_t)frexpf},
    {"modf", (uintptr_t)modf},
    {"modff", (uintptr_t)modff},
    {"scalbn", (uintptr_t)scalbn},
    {"scalbnf", (uintptr_t)scalbnf},
    {"ilogb", (uintptr_t)ilogb},
    {"ilogbf", (uintptr_t)ilogbf},
    {"logb", (uintptr_t)logb},
    {"logbf", (uintptr_t)logbf},
    {"nan", (uintptr_t)nan},
    {"nanf", (uintptr_t)nanf},
    {"pledge", (uintptr_t)pledge},
    {"unveil", (uintptr_t)unveil},
    {"unveil_flags", (uintptr_t)unveil_flags},
    {"prctl", (uintptr_t)prctl},
    {"micros_set_no_new_privs", (uintptr_t)micros_set_no_new_privs},
    {"micros_get_no_new_privs", (uintptr_t)micros_get_no_new_privs},
};

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static void wr_u64(uint8_t *p, uint64_t v)
{
    for (size_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)(v >> (i * 8U));
    }
}

static uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1U) & ~(a - 1U);
}

static bool lookup_export(const char *name, uintptr_t *addr_out)
{
    for (size_t i = 0U; i < sizeof(c17_exports) / sizeof(c17_exports[0]); ++i) {
        if (strcmp(c17_exports[i].name, name) == 0) {
            *addr_out = c17_exports[i].addr;
            return true;
        }
    }
    return false;
}

static int ldso_run_cli(int argc, char **argv)
{
    struct micros_dl_exec_opts opts = {
        .target_path = NULL,
        .target_fd = -1,
        .library_path = NULL,
        .secure_mode = false,
        .list_only = false,
        .verify_only = false,
    };

    /* Fast path: VFS PT_INTERP execve/spawn invocation:
     *   ld.so --exec[-secure] <path> -- <orig_argv...>
     *   ld.so --exec-fd[-secure] <fd> -- <orig_argv...> */
    if (argc >= 4 && strcmp(argv[3], "--") == 0) {
        bool is_exec = strcmp(argv[1], "--exec") == 0;
        bool is_exec_sec = strcmp(argv[1], "--exec-secure") == 0;
        bool is_fd = strcmp(argv[1], "--exec-fd") == 0;
        bool is_fd_sec = strcmp(argv[1], "--exec-fd-secure") == 0;

        if (is_exec || is_exec_sec) {
            opts.target_path = argv[2];
            opts.secure_mode = is_exec_sec;
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
        if (is_fd || is_fd_sec) {
            char *endp = NULL;
            long fd;

            if (argv[2][0] < '0' || argv[2][0] > '9') {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            fd = strtol(argv[2], &endp, 10);
            if (endp == NULL || endp == argv[2] || *endp != '\0' || fd < 0 || fd > 1024) {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            opts.target_fd = (int)fd;
            opts.target_path = "<fd>";
            opts.secure_mode = is_fd_sec;
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
    }

    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--list") == 0) {
            opts.list_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--verify") == 0) {
            opts.verify_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--library-path") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "ld.so: --library-path requires an argument\n");
                return 2;
            }
            opts.library_path = argv[i + 1];
            i += 2;
            continue;
        }
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    opts.target_path = argv[i];
    return micros_dl_exec_pie(&opts, argc - i, argv + i);
}

int main(int argc, char **argv)
{
    uint64_t payload_va = c17_anchor.payload_va;
    uint64_t payload_size = c17_anchor.payload_size;

    micros_dl_register_host_exports(
        c17_exports, sizeof(c17_exports) / sizeof(c17_exports[0])
    );

    if (payload_va == 0U || payload_size < 64U) {
        return ldso_run_cli(argc, argv);
    }

    const uint8_t *p = (const uint8_t *)(uintptr_t)payload_va;

    if (memcmp(p, C17_BIN_MAGIC, 16U) != 0 || rd_u32(p + 16U) != C17_BIN_VERSION) {
        (void)fprintf(stderr, "c17 crt0: invalid payload header\n");
        return 126;
    }

    uint64_t text_size = rd_u32(p + 24U);
    uint64_t rodata_size = rd_u32(p + 28U);
    uint64_t data_size = rd_u32(p + 32U);
    uint64_t bss_size = rd_u32(p + 36U);
    uint64_t entry_off = rd_u32(p + 40U);
    uint64_t int_cnt = rd_u32(p + 44U);
    uint64_t ext_cnt = rd_u32(p + 48U);
    uint64_t str_size = rd_u32(p + 52U);

    if (
        text_size == 0U
        || entry_off >= text_size
        || (entry_off & 3U) != 0U
        || text_size > payload_size - 64U
        || rodata_size > payload_size - 64U - text_size
        || data_size > payload_size - 64U - text_size - rodata_size
        || bss_size > UINT64_C(64) * 1024U * 1024U
    ) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }

    uint64_t off_text = 64U;
    uint64_t off_rodata = off_text + text_size;
    uint64_t off_data = off_rodata + rodata_size;
    uint64_t off_int = off_data + data_size;
    uint64_t rem = payload_size - off_int;

    if (int_cnt > rem / 16U) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }
    uint64_t off_ext = off_int + int_cnt * 16U;

    rem = payload_size - off_ext;
    if (ext_cnt > rem / 24U) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }
    uint64_t off_str = off_ext + ext_cnt * 24U;

    if (str_size > payload_size - off_str) {
        (void)fprintf(stderr, "c17 crt0: corrupt payload bounds\n");
        return 126;
    }

    uint64_t text_pages = align_up(text_size, C17_PAGE_SIZE);
    uint64_t rodata_pages = rodata_size > 0U ? align_up(rodata_size, C17_PAGE_SIZE) : 0U;
    uint64_t rw_bytes = data_size + bss_size;
    uint64_t rw_pages = rw_bytes > 0U ? align_up(rw_bytes, C17_PAGE_SIZE) : 0U;
    uint64_t total_pages = text_pages + rodata_pages + rw_pages;

    void *mem = mmap(
        NULL,
        (size_t)total_pages,
        PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS,
        -1,
        0
    );
    if (mem == MAP_FAILED) {
        (void)fprintf(stderr, "c17 crt0: mmap failed\n");
        return 126;
    }

    uint8_t *base = (uint8_t *)mem;
    uint64_t base_va = (uint64_t)(uintptr_t)base;

    memcpy(base, p + off_text, (size_t)text_size);
    if (rodata_size > 0U) {
        memcpy(base + text_pages, p + off_rodata, (size_t)rodata_size);
    }
    if (data_size > 0U) {
        memcpy(base + text_pages + rodata_pages, p + off_data, (size_t)data_size);
    }

    /* Apply internal 64-bit pointer fixups (rodata/data only; zero text relocations). */
    for (uint64_t i = 0U; i < int_cnt; ++i) {
        const uint8_t *rec = p + off_int + i * 16U;
        uint64_t patch_off = rd_u64(rec);
        uint64_t target_off = rd_u64(rec + 8U);

        if (patch_off < text_pages || patch_off > total_pages - 8U || target_off >= total_pages) {
            (void)fprintf(stderr, "c17 crt0: invalid internal fixup\n");
            (void)munmap(mem, (size_t)total_pages);
            return 126;
        }
        wr_u64(base + patch_off, base_va + target_off);
    }

    /* Apply external libc GOT/pointer fixups. */
    const char *strtab = (const char *)(p + off_str);

    for (uint64_t i = 0U; i < ext_cnt; ++i) {
        const uint8_t *rec = p + off_ext + i * 24U;
        uint64_t patch_off = rd_u64(rec);
        uint32_t name_off = rd_u32(rec + 8U);
        int64_t addend = (int64_t)rd_u64(rec + 16U);
        uintptr_t sym_addr = 0U;

        if (
            patch_off < text_pages
            || patch_off > total_pages - 8U
            || name_off >= str_size
            || memchr(strtab + name_off, '\0', (size_t)(str_size - name_off)) == NULL
        ) {
            (void)fprintf(stderr, "c17 crt0: invalid external fixup\n");
            (void)munmap(mem, (size_t)total_pages);
            return 126;
        }
        if (!lookup_export(strtab + name_off, &sym_addr)) {
            (void)fprintf(stderr, "c17 crt0: unresolved symbol '%s'\n", strtab + name_off);
            (void)munmap(mem, (size_t)total_pages);
            return 127;
        }
        wr_u64(base + patch_off, (uint64_t)sym_addr + (uint64_t)addend);
    }

    /* Enforce strict W^X before jumping into compiled RISC-V64 code. */
    if (mprotect(base, (size_t)text_pages, PROT_READ | PROT_EXEC) != 0) {
        (void)fprintf(stderr, "c17 crt0: mprotect(RX) failed\n");
        (void)munmap(mem, (size_t)total_pages);
        return 126;
    }
    if (rodata_pages > 0U && mprotect(base + text_pages, (size_t)rodata_pages, PROT_READ) != 0) {
        (void)fprintf(stderr, "c17 crt0: mprotect(R) failed\n");
        (void)munmap(mem, (size_t)total_pages);
        return 126;
    }
#if defined(__riscv)
    __asm__ volatile("fence.i" ::: "memory");
#endif

    int (*user_main)(int, char **) = (int (*)(int, char **))(uintptr_t)(base_va + entry_off);
    int rc = user_main(argc, argv);

    (void)fflush(NULL);
    (void)munmap(mem, (size_t)total_pages);
    return rc;
}
