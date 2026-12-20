#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile test-qemu-os-full runtime probe PIEs and shared libraries via micros-rv64-cc."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import gzip
from pathlib import Path
import struct
import subprocess
import sys

ET_DYN = 3
EM_RISCV = 243
EF_RISCV_RVC = 0x1
PT_INTERP = 3


PROBE_SOURCES: dict[str, str] = {
    "calc.c": """\
int g_k = 7;

int calc(int x)
{
    return x * 6 + g_k;
}
""",
    "hello.c": """\
#include <stdio.h>

extern int calc(int x);

int main(void)
{
    printf("OSFULL_HELLO=%d\\n", calc(5));
    return 0;
}
""",
    "plug.c": """\
#include <string.h>

const char *ptag = "SO_V1";

int pfn(int a)
{
    return a * 3 + (int)strlen(ptag);
}
""",
    "dlhost.c": """\
#include <dlfcn.h>
#include <stdio.h>

extern int calc(int x);

int main(void)
{
    void *h = dlopen("/usr/libexec/osfull/libplug.so", RTLD_NOW);
    if (h == NULL) {
        return 1;
    }
    int (*f)(int) = (int (*)(int))dlsym(h, "pfn");
    if (f == NULL) {
        dlclose(h);
        return 2;
    }
    printf("DL_SO=%d\\n", calc(4) + f(10));
    dlclose(h);
    return 0;
}
""",
    "fplug.c": """\
#include <math.h>

double fplug(float x, double y)
{
    return sqrt((double)x * y) + 0.5;
}
""",
    "fpcalc.c": """\
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    volatile double nz = -0.0;
    volatile double n = NAN;
    volatile double inf = INFINITY;
    float f = 4.0f;
    void *h = dlopen("/usr/libexec/osfull/libfplug.so", RTLD_NOW);
    if (h == NULL) {
        return 1;
    }
    double (*fp)(float, double) = (double (*)(float, double))dlsym(h, "fplug");
    if (fp == NULL) {
        dlclose(h);
        return 2;
    }
    int ok = (nz == 0.0) && (!nz) && (n != n) && isnan(n) && isinf(inf) && signbit(nz);
    double t = sin(0.5) * sin(0.5) + cos(0.5) * cos(0.5);
    printf("FP_OK=%.4f %.4f %.1f %.2f %d\\n", sqrt(2.0), t, pow(2.0, 5.0), fp(f, 9.0), ok);
    dlclose(h);
    return 0;
}
""",
    "sdkapp.c": """\
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/sysinfo.h>

struct arg {
    int base;
    int out;
};

static void *wrk(void *p)
{
    struct arg *a = (struct arg *)p;
    a->out = a->base * 3 + 1;
    return NULL;
}

int main(void)
{
    _Static_assert(sizeof(long) == 8, "lp64");
    struct arg a = {.base = 14, .out = 0};
    pthread_t th;
    assert(pthread_create(&th, NULL, wrk, &a) == 0 && pthread_join(th, NULL) == 0);
    struct micros_load_info li = {0};
    struct in_addr ia;
    assert(getloadinfo(&li) == 0 && li.online_harts == 4
           && inet_pton(AF_INET, "10.0.2.16", &ia) == 1 && htons(80) == 0x5000);
    errno = ENOENT;
    fprintf(stderr, "SDK_ERR=%d\\n", errno);
    printf("SDK_SELF=%d %u %s\\n", a.out, li.online_harts, __func__);
    return 0;
}
""",
    "base.c": """\
int g_b = 5;

int base_fn(int x)
{
    return x * 2 + g_b;
}
""",
    "mid.c": """\
extern int base_fn(int x);

int mid_fn(int x)
{
    return base_fn(x) + 10;
}
""",
    "dynapp.c": """\
#include <dlfcn.h>
#include <stdio.h>

extern int mid_fn(int x);

int main(void)
{
    void *p = dlsym(RTLD_DEFAULT, "base_fn");
    printf("DYN_OK=%d %d\\n", mid_fn(7), p != NULL);
    return 0;
}
""",
    "m14_2.c": """\
#include <stdio.h>
static __attribute__((noinline)) int helper(int x) {
  int y = x + 10;
  return y * 2;
}
int main(void) {
  int a = helper(5);
  int b = helper(a);
  printf("M14_2_RUN=%d\\n", b);
  return b == 80 ? 0 : 1;
}
""",
    "crasher.c": """\
#include <fcntl.h>
#include <unistd.h>

int main(void)
{
    int f = open("/tmp/c.once", O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (f >= 0) {
        (void)close(f);
        *(volatile int *)0 = 1;
    }
    f = open("/tmp/c.ok", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (f >= 0) {
        (void)write(f, "HEALED\\n", 7);
        (void)close(f);
    }
    for (;;) {
        (void)sleep(1);
    }
}
""",
    "sbdemo.c": """\
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sandbox.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "kill") == 0) {
        if (pledge("stdio", NULL) != 0) {
            return 2;
        }
        (void)open("/persist/out.txt", O_RDONLY);
        return 3;
    }
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 0
        || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
        || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) {
        return 4;
    }
    if (unveil("/persist", "r") != 0 || unveil(NULL, NULL) != 0
        || unveil("/etc", "r") != -1 || errno != EPERM) {
        return 5;
    }
    int f = open("/persist/out.txt", O_RDONLY);
    if (f < 0) {
        return 6;
    }
    (void)close(f);
    if (open("/etc/passwd", O_RDONLY) != -1 || errno != ENOENT) {
        return 7;
    }
    if (pledge("stdio rpath error", NULL) != 0
        || pledge("stdio rpath proc", NULL) != -1 || errno != EPERM) {
        return 8;
    }
    if (mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED
        || errno != EACCES) {
        return 9;
    }
    if (socket(AF_INET, SOCK_STREAM, 0) != -1 || errno != EPERM
        || fork() != -1 || errno != EPERM) {
        return 10;
    }
    printf("SBDEMO_OK=1\\n");
    return 0;
}
""",
    "swapdemo.c": """\
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/swap.h>
#include <sys/wait.h>
#include <unistd.h>

static void fp(unsigned char *p, int d)
{
    for (int k = 0; k < 4096; k += 64) {
        p[k] = (unsigned char)((d * 37 + k) & 255);
        p[k + 1] = (unsigned char)(((d >> 8) ^ (k >> 6)) & 255);
    }
    p[4095] = (unsigned char)((d * 13 + 7) & 255);
}

static int cp(unsigned char *p, int d)
{
    for (int k = 0; k < 4096; k += 64) {
        if (p[k] != (unsigned char)((d * 37 + k) & 255)
            || p[k + 1] != (unsigned char)(((d >> 8) ^ (k >> 6)) & 255)) {
            return 0;
        }
    }
    return p[4095] == (unsigned char)((d * 13 + 7) & 255);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return 1;
    }
    if (strcmp(argv[1], "over") == 0) {
        int n = 2176;
        unsigned char *a = (unsigned char *)mmap(
            NULL, (size_t)n * 4096U, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
        );
        if (a == MAP_FAILED) {
            return 2;
        }
        for (int i = 0; i < n; ++i) {
            fp(a + (size_t)i * 4096U, i + 1);
        }
        for (int i = 0; i < n; ++i) {
            if (!cp(a + (size_t)i * 4096U, i + 1)) {
                return 3;
            }
        }
        (void)munmap(a, (size_t)n * 4096U);
        printf("OVER_OK=%d\\n", n);
        return 0;
    }
    if (strcmp(argv[1], "cmf") == 0) {
        int n = 32;
        unsigned char *a = (unsigned char *)mmap(
            NULL, (size_t)n * 4096U, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
        );
        if (a == MAP_FAILED) {
            return 4;
        }
        for (int i = 0; i < 16; ++i) {
            fp(a + (size_t)i * 4096U, 100 + i);
        }
        if (mlock(a, 16384U) != 0) {
            return 5;
        }
        char *mb = (char *)malloc(512U);
        int fd = open("/proc/meminfo", O_RDONLY);
        ssize_t nr = fd >= 0 ? read(fd, mb, 511U) : 0;
        if (fd >= 0) {
            (void)close(fd);
        }
        mb[nr > 0 ? nr : 0] = '\\0';
        if (strstr(mb, "Mlocked:\\t16 kB") == NULL) {
            free(mb);
            return 15;
        }
        free(mb);
        for (int i = 16; i < 20; ++i) {
            fp(a + (size_t)i * 4096U, 100 + i);
        }
        if (!cp(a + 4U * 4096U, 104) || !cp(a + 5U * 4096U, 105)) {
            return 6;
        }
        for (int i = 20; i < n; ++i) {
            fp(a + (size_t)i * 4096U, 100 + i);
        }
        pid_t pid = fork();
        if (pid < 0) {
            return 7;
        }
        if (pid == 0) {
            for (int i = 0; i < n; ++i) {
                if (!cp(a + (size_t)i * 4096U, 100 + i)) {
                    _exit(11);
                }
                a[(size_t)i * 4096U] ^= 255U;
            }
            _exit(0);
        }
        int st = 0;
        if (waitpid(pid, &st, 0) != pid || st != 0) {
            return 8;
        }
        for (int i = 0; i < n; ++i) {
            if (!cp(a + (size_t)i * 4096U, 100 + i)) {
                return 9;
            }
        }
        if (munlock(a, 16384U) != 0) {
            return 10;
        }
        (void)munmap(a, (size_t)n * 4096U);
        printf("CMF_OK=%d\\n", n);
        return 0;
    }
    if (strcmp(argv[1], "oom") == 0) {
        int n = 33000;
        volatile unsigned char *a = (volatile unsigned char *)mmap(
            NULL, (size_t)n * 4096U, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
        );
        if ((void *)a == MAP_FAILED) {
            return 12;
        }
        for (int i = 0; i < n; ++i) {
            a[(size_t)i * 4096U] = (unsigned char)i;
        }
        return 13;
    }
    return 14;
}
""",
    "cgdemo.c": """\
#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/cgroup.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int do_pids(void)
{
    int p[2];
    if (pipe(p) < 0) {
        return 2;
    }
    pid_t c1 = fork();
    if (c1 < 0) {
        return 3;
    }
    if (c1 == 0) {
        char b;
        (void)close(p[1]);
        (void)read(p[0], &b, 1);
        _exit(0);
    }
    (void)close(p[0]);
    pid_t c2 = fork();
    int ok = (c2 < 0 && (errno == EAGAIN || errno == ENOMEM));
    (void)close(p[1]);
    (void)waitpid(c1, NULL, 0);
    if (!ok) {
        return 4;
    }
    pid_t c3 = fork();
    if (c3 < 0) {
        return 5;
    }
    if (c3 == 0) {
        _exit(0);
    }
    (void)waitpid(c3, NULL, 0);
    puts("CG_PIDS_OK");
    return 0;
}

static int do_oom(void)
{
    volatile unsigned char *m = (volatile unsigned char *)mmap(
        NULL, 131072U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0
    );
    if ((void *)m == MAP_FAILED) {
        return 6;
    }
    for (int i = 0; i < 32; ++i) {
        m[i * 4096] = (unsigned char)i;
    }
    return 0;
}

static int do_setns(void)
{
    int a[2];
    int b[2];
    char h[64];
    if (pipe(a) < 0 || pipe(b) < 0) {
        return 7;
    }
    pid_t c = fork();
    if (c == 0) {
        (void)close(a[0]);
        (void)close(b[1]);
        if (unshare(CLONE_NEWUTS) < 0 || sethostname("nsbox", 5) < 0) {
            _exit(8);
        }
        FILE *f = fopen("/proc/self/ns", "r");
        int id = 0;
        if (f != NULL) {
            (void)fscanf(f, "uts:[%d]", &id);
            (void)fclose(f);
        }
        (void)write(a[1], &id, sizeof(id));
        char x;
        (void)read(b[0], &x, 1);
        _exit(0);
    }
    (void)close(a[1]);
    (void)close(b[0]);
    int id = 0;
    (void)read(a[0], &id, sizeof(id));
    int r = setns(id, CLONE_NEWUTS);
    memset(h, 0, sizeof(h));
    (void)gethostname(h, sizeof(h));
    int ok = (r == 0 && strcmp(h, "nsbox") == 0);
    (void)setns(0, CLONE_NEWUTS);
    memset(h, 0, sizeof(h));
    (void)gethostname(h, sizeof(h));
    ok = ok && (strcmp(h, "micros") == 0);
    (void)close(b[1]);
    (void)waitpid(c, NULL, 0);
    if (!ok) {
        return 9;
    }
    puts("SETNS_OK");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return 1;
    }
    if (strcmp(argv[1], "pids") == 0) {
        return do_pids();
    }
    if (strcmp(argv[1], "oom") == 0) {
        return do_oom();
    }
    if (strcmp(argv[1], "setns") == 0) {
        return do_setns();
    }
    return 1;
}
""",
    "smpdemo.c": """\
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>

struct warg {
    int id;
    int ok;
    pthread_barrier_t *b4;
};

static void *wrk(void *p)
{
    struct warg *w = (struct warg *)p;
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(w->id, &s);
    if (sched_setaffinity(0, sizeof(s), &s) != 0) {
        return NULL;
    }
    pthread_barrier_t b1;
    pthread_barrier_init(&b1, NULL, 1U);
    pthread_barrier_wait(w->b4);
    for (int i = 0; i < 50; ++i) {
        if (sched_getcpu() != w->id) {
            pthread_barrier_destroy(&b1);
            return NULL;
        }
        pthread_barrier_wait(&b1);
    }
    pthread_barrier_wait(w->b4);
    pthread_barrier_destroy(&b1);
    w->ok = 1;
    return NULL;
}

static int do_pin(void)
{
    cpu_set_t s;
    cpu_set_t g;
    for (int c = 0; c < 4; ++c) {
        CPU_ZERO(&s);
        CPU_SET(c, &s);
        if (sched_setaffinity(0, sizeof(s), &s) != 0) {
            return 2;
        }
        if (sched_getcpu() != c) {
            return 3;
        }
        CPU_ZERO(&g);
        if (sched_getaffinity(0, sizeof(g), &g) != 0 || !CPU_ISSET(c, &g) || CPU_COUNT(&g) != 1) {
            return 4;
        }
    }
    CPU_ZERO(&s);
    CPU_SET(9, &s);
    if (sched_setaffinity(0, sizeof(s), &s) == 0 || errno != EINVAL) {
        return 5;
    }
    CPU_ZERO(&s);
    for (int c = 0; c < 4; ++c) {
        CPU_SET(c, &s);
    }
    if (sched_setaffinity(0, sizeof(s), &s) != 0) {
        return 6;
    }
    puts("PIN_OK");
    return 0;
}

static int do_mt(void)
{
    pthread_t t[4];
    struct warg a[4];
    pthread_barrier_t b4;
    pthread_barrier_init(&b4, NULL, 4U);
    for (int i = 0; i < 4; ++i) {
        a[i].id = i;
        a[i].ok = 0;
        a[i].b4 = &b4;
        if (pthread_create(&t[i], NULL, wrk, &a[i]) != 0) {
            return 7;
        }
    }
    for (int i = 0; i < 4; ++i) {
        pthread_join(t[i], NULL);
        if (!a[i].ok) {
            return 8;
        }
    }
    pthread_barrier_destroy(&b4);
    puts("MT_AFF_OK");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return 1;
    }
    if (strcmp(argv[1], "pin") == 0) {
        return do_pin();
    }
    if (strcmp(argv[1], "mt") == 0) {
        return do_mt();
    }
    if (strcmp(argv[1], "cpu") == 0) {
        printf("CPU=%d\\n", sched_getcpu());
        return 0;
    }
    if (strcmp(argv[1], "mask") == 0) {
        cpu_set_t g;
        CPU_ZERO(&g);
        if (sched_getaffinity(0, sizeof(g), &g) != 0) {
            return 9;
        }
        printf("MASK=0x%lx\\n", g.__bits[0]);
        return 0;
    }
    return 1;
}
""",
    "blkdemo.c": """\
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/blkdev.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "tamper") == 0) {
        int f = open(argv[2], O_RDWR);
        unsigned char b = 0;
        if (f < 0 || pread(f, &b, 1, 8192) != 1) {
            return 1;
        }
        b ^= 1U;
        if (pwrite(f, &b, 1, 8192) != 1) {
            (void)close(f);
            return 1;
        }
        (void)close(f);
        return 0;
    }
    printf("FREE_LOOP=%d\\n", micros_loop_find_free());
    return 0;
}
""",
    "mtdemo.c": """\
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <unistd.h>

int main(void)
{
    int a = mount("tmpfs", "/mnt", "tmpfs", MS_NOEXEC, "size=8k");
    int fd = open("/mnt/f", O_RDWR | O_CREAT, 0755);
    if (fd >= 0) {
        (void)write(fd, "abcd", 4);
    }
    errno = 0;
    void *p = mmap(NULL, 4096U, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    int e1 = errno;
    if (fd >= 0) {
        (void)close(fd);
    }
    int b = mount("", "/mnt", "", MS_REMOUNT | MS_RDONLY, NULL);
    errno = 0;
    int gfd = open("/mnt/g", O_WRONLY | O_CREAT, 0644);
    int e2 = (gfd < 0) ? errno : 0;
    if (gfd >= 0) {
        (void)close(gfd);
    }
    int c = umount("/mnt");
    printf("MT_C=%d %d %d %d %d\\n", a, p == MAP_FAILED && e1 == EACCES, b, e2 == EROFS, c);
    return 0;
}
""",
    "m17mem.c": """\
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void kid(int k, int r, int g)
{
    int n = 4096;
    unsigned char *a = (unsigned char *)mmap(
        NULL, (size_t)n * 4096U, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0
    );
    if (a == MAP_FAILED) {
        _exit(1);
    }
    for (int i = 0; i < n; ++i) {
        a[(size_t)i * 4096U] = (unsigned char)((k * 31 + i) & 255);
    }
    char b = 1;
    if (write(r, &b, 1) != 1 || read(g, &b, 1) != 1) {
        _exit(2);
    }
    for (int i = 0; i < n; ++i) {
        if (a[(size_t)i * 4096U] != (unsigned char)((k * 31 + i) & 255)) {
            _exit(3);
        }
    }
    (void)munmap(a, (size_t)n * 4096U);
    _exit(0);
}

int main(void)
{
    int r[2];
    int g[2];
    pid_t p[3];
    int st = 0;
    char b = 1;
    if (pipe(r) != 0 || pipe(g) != 0) {
        return 1;
    }
    for (int k = 0; k < 3; ++k) {
        p[k] = fork();
        if (p[k] < 0) {
            return 2;
        }
        if (p[k] == 0) {
            kid(k + 1, r[1], g[0]);
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (read(r[0], &b, 1) != 1) {
            return 3;
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (write(g[1], &b, 1) != 1) {
            return 4;
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (waitpid(p[k], &st, 0) != p[k] || st != 0) {
            return 5;
        }
    }
    if (mmap((void *)(uintptr_t)0x40000000ULL, 4096U, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED
        || mmap((void *)(uintptr_t)0x7fe00000ULL, 4096U, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED) {
        return 6;
    }
    unsigned char *a = (unsigned char *)mmap(
        (void *)(uintptr_t)0x1000000000ULL, 4096U, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0
    );
    unsigned char *c = (unsigned char *)mmap(
        (void *)(uintptr_t)0x2000000000ULL, 4096U, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0
    );
    if (a == MAP_FAILED || c == MAP_FAILED) {
        return 7;
    }
    a[0] = 0x64U;
    c[0] = 0x28U;
    c[4095] = 0x82U;
    pid_t f = fork();
    if (f < 0) {
        return 8;
    }
    if (f == 0) {
        if (a[0] != 0x64U || c[0] != 0x28U) {
            _exit(9);
        }
        c[0] = 0xd7U;
        c[4095] = 0x7dU;
        _exit(0);
    }
    if (waitpid(f, &st, 0) != f || st != 0 || a[0] != 0x64U || c[0] != 0x28U || c[4095] != 0x82U) {
        return 10;
    }
    (void)munmap(a, 4096U);
    (void)munmap(c, 4096U);
    printf("M17_MEM_OK=48M_64G_128G\\n");
    return 0;
}
""",
    "bigpie.c": """\
#include <stdio.h>

unsigned char big[9437184] = {
    [0] = 0x5a,
    [1] = 0xa5,
    [2] = 0x3c,
    [3] = 0xc3,
    [9437182] = 0x42,
};

int main(void)
{
    volatile unsigned char *p = big;
    p[9437183] = 0x7eU;
    if (p[0] != 0x5aU || p[3] != 0xc3U || p[4718592] != 0U
        || p[9437182] != 0x42U || p[9437183] != 0x7eU) {
        return 1;
    }
    printf("M17_PIE_OK=9M\\n");
    return 0;
}
""",
}


def _verify_rv64_elf(path: Path, expect_interp: bool) -> None:
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise RuntimeError(f"{path}: not an ELF64 little-endian binary")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_flags = struct.unpack_from("<I", data, 48)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    if e_type != ET_DYN or e_machine != EM_RISCV:
        raise RuntimeError(f"{path}: expected ET_DYN EM_RISCV, got type={e_type} machine={e_machine}")
    if (e_flags & ~EF_RISCV_RVC) != 0:
        raise RuntimeError(f"{path}: forbidden RISC-V float/ABI e_flags=0x{e_flags:x}")
    interp = None
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        p_type = struct.unpack_from("<I", data, off)[0]
        if p_type == PT_INTERP:
            p_offset, _, _, p_filesz = struct.unpack_from("<QQQQ", data, off + 8)
            interp = data[p_offset : p_offset + p_filesz].rstrip(b"\x00").decode("ascii")
            break
    if expect_interp and interp != "/lib/ld.so":
        raise RuntimeError(f"{path}: expected PT_INTERP /lib/ld.so, got {interp!r}")
    if not expect_interp and interp is not None:
        raise RuntimeError(f"{path}: shared library must not have PT_INTERP ({interp!r})")


def _run(cmd: list[str]) -> None:
    res = subprocess.run(cmd, check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"command failed ({res.returncode}): {' '.join(cmd)}\n{res.stdout}")


def build_os_full_probes(sysroot: Path, out_dir: Path, ar_bin: Path | None, jobs: int) -> None:
    cc = sysroot / "bin" / "micros-rv64-cc"
    if not cc.is_file():
        raise FileNotFoundError(f"missing sysroot wrapper: {cc}")
    ar = ar_bin if ar_bin is not None else (sysroot / "bin" / "micros-rv64-ar")
    if not ar.is_file():
        raise FileNotFoundError(f"missing ar tool: {ar}")
    src_dir = out_dir / "src"
    obj_dir = out_dir / "obj"
    src_dir.mkdir(parents=True, exist_ok=True)
    obj_dir.mkdir(parents=True, exist_ok=True)

    for name, content in PROBE_SOURCES.items():
        (src_dir / name).write_text(content, encoding="utf-8", newline="\n")
    (out_dir / "m14_2.c").write_text(PROBE_SOURCES["m14_2.c"], encoding="utf-8", newline="\n")

    # Stage 1: build calc.o + shared libraries (must finish before linking dependents).
    stage1_cmds = [
        [str(cc), "-O2", "-c", str(src_dir / "calc.c"), "-o", str(obj_dir / "calc.o")],
        [str(cc), "-O2", "-shared", "-fPIC", str(src_dir / "plug.c"), "-o", str(out_dir / "libplug.so")],
        [str(cc), "-O2", "-shared", "-fPIC", str(src_dir / "fplug.c"), "-o", str(out_dir / "libfplug.so")],
        [
            str(cc), "-O2", "-shared", "-fPIC", "-Wl,-soname,libbase.so",
            str(src_dir / "base.c"), "-o", str(out_dir / "libbase.so"),
        ],
    ]
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        for fut in [pool.submit(_run, cmd) for cmd in stage1_cmds]:
            fut.result()

    # Archive libcalc.a and build libmid.so (depends on libbase.so).
    libcalc_a = out_dir / "libcalc.a"
    if libcalc_a.exists():
        libcalc_a.unlink()
    _run([str(ar), "rcs", str(libcalc_a), str(obj_dir / "calc.o")])
    _run([
        str(cc), "-O2", "-shared", "-fPIC",
        str(src_dir / "mid.c"),
        f"-L{out_dir}", "-lbase",
        "-Wl,--enable-new-dtags,-soname,libmid.so,-rpath,$ORIGIN",
        "-o", str(out_dir / "libmid.so"),
    ])

    # Stage 2: compile & link all standalone probe PIEs in parallel.
    bigpie_raw = obj_dir / "bigpie"
    stage2_cmds = [
        [str(cc), "-O2", str(src_dir / "hello.c"), f"-L{out_dir}", "-lcalc", "-o", str(out_dir / "hello")],
        [str(cc), "-O2", str(src_dir / "dlhost.c"), f"-L{out_dir}", "-lcalc", "-o", str(out_dir / "dlhost")],
        [str(cc), "-O2", str(src_dir / "fpcalc.c"), "-lm", "-o", str(out_dir / "fpcalc")],
        [str(cc), "-O2", str(src_dir / "sdkapp.c"), "-lpthread", "-o", str(out_dir / "sdkapp")],
        [
            str(cc), "-O2", str(src_dir / "dynapp.c"),
            f"-L{out_dir}", "-lmid", "-Wl,--enable-new-dtags,-rpath,/usr/libexec/osfull",
            "-o", str(out_dir / "dynapp"),
        ],
        [
            str(cc), "-O2", str(src_dir / "dynapp.c"),
            f"-L{out_dir}", "-lmid",
            "-o", str(out_dir / "dynapp_norp"),
        ],
        [
            str(cc), "-gdwarf-4", "-O0", "-fno-omit-frame-pointer",
            f"-fdebug-prefix-map={src_dir}=/usr/libexec/osfull",
            str(src_dir / "m14_2.c"), "-o", str(out_dir / "m14_2"),
        ],
        [str(cc), "-O2", str(src_dir / "crasher.c"), "-o", str(out_dir / "crasher")],
        [str(cc), "-O2", str(src_dir / "sbdemo.c"), "-o", str(out_dir / "sbdemo")],
        [str(cc), "-O2", str(src_dir / "swapdemo.c"), "-o", str(out_dir / "swapdemo")],
        [str(cc), "-O2", str(src_dir / "cgdemo.c"), "-o", str(out_dir / "cgdemo")],
        [str(cc), "-O2", str(src_dir / "smpdemo.c"), "-lpthread", "-o", str(out_dir / "smpdemo")],
        [str(cc), "-O2", str(src_dir / "blkdemo.c"), "-o", str(out_dir / "blkdemo")],
        [str(cc), "-O2", str(src_dir / "mtdemo.c"), "-o", str(out_dir / "mtdemo")],
        [str(cc), "-O2", str(src_dir / "m17mem.c"), "-o", str(out_dir / "m17mem")],
        [str(cc), "-O2", str(src_dir / "bigpie.c"), "-o", str(bigpie_raw)],
    ]
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        for fut in [pool.submit(_run, cmd) for cmd in stage2_cmds]:
            fut.result()

    for shlib in ("libplug.so", "libfplug.so", "libbase.so", "libmid.so"):
        _verify_rv64_elf(out_dir / shlib, expect_interp=False)
    for pie in (
        "hello", "dlhost", "fpcalc", "sdkapp", "dynapp", "dynapp_norp",
        "m14_2", "crasher", "sbdemo", "swapdemo", "cgdemo", "smpdemo", "blkdemo", "mtdemo", "m17mem",
    ):
        _verify_rv64_elf(out_dir / pie, expect_interp=True)
    _verify_rv64_elf(bigpie_raw, expect_interp=True)
    raw_bytes = bigpie_raw.read_bytes()
    if len(raw_bytes) < 9437184:
        raise RuntimeError(f"bigpie too small: {len(raw_bytes)} < 9437184")
    with (out_dir / "bigpie.gz").open("wb") as fh:
        with gzip.GzipFile(filename="", mode="wb", fileobj=fh, compresslevel=9, mtime=0) as gz:
            gz.write(raw_bytes)

    (out_dir / "stamp").write_text("ok\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sysroot", type=Path, required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--ar", type=Path, default=None)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args(argv)
    build_os_full_probes(args.sysroot, args.out_dir, args.ar, args.jobs)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
