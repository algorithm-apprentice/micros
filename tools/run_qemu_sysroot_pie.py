#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile RV64 PIE + shared library with upstream Clang/LLD --sysroot and verify on 4-hart QEMU ext2 root (M21.1)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_os_image
from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import PASS, verify_host_ext2


LIBCALC_C = r"""
#include <math.h>
#include <pthread.h>

static int g_ctor_ran = 0;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_acc = 0;

__attribute__((constructor))
static void libcalc_init(void)
{
    g_ctor_ran = 77;
}

int libcalc_ctor_state(void)
{
    return g_ctor_ran;
}

double libcalc_eval(double x)
{
    return sqrt(x * x + 9.0) + sin(0.0);
}

int libcalc_bump(int delta)
{
    pthread_mutex_lock(&g_mu);
    g_acc += delta;
    int v = g_acc;
    pthread_mutex_unlock(&g_mu);
    return v;
}
"""

PROBE_C = r"""
#include <arpa/inet.h>
#include <dlfcn.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fenv.h>
#include <fts.h>
#include <getopt.h>
#include <langinfo.h>
#include <libintl.h>
#include <locale.h>
#include <math.h>
#include <netdb.h>
#include <paths.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/queue.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sysexits.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <util.h>
#include <utime.h>

_Static_assert(__BITS(63, 0) == ~0ULL, "__BITS(63, 0) must be all ones");
_Static_assert(roundup2(0x100000005ULL, 16U) == 0x100000010ULL, "roundup2 64-bit mask");
_Static_assert(MAXSYMLINKS > 0, "MAXSYMLINKS must resolve");

extern int libcalc_ctor_state(void);
extern double libcalc_eval(double x);
extern int libcalc_bump(int delta);

struct item {
    int v;
    TAILQ_ENTRY(item) link;
};

static int g_cleanup_ran = 0;
static volatile sig_atomic_t g_usr1_hits = 0;
static volatile sig_atomic_t g_usr2_hits = 0;

static void on_usr1(int sig)
{
    (void)sig;
    ++g_usr1_hits;
}

static void on_usr2_nested(int sig)
{
    (void)sig;
    ++g_usr2_hits;
    (void)raise(SIGUSR1);
}

static void cleanup_cb(void *arg)
{
    int *p = (int *)arg;
    __atomic_fetch_add(p, 1, __ATOMIC_RELAXED);
}

static void *worker_fn(void *arg)
{
    int id = *(int *)arg;
    int res = 0;
    pthread_cleanup_push(cleanup_cb, &g_cleanup_ran);
    res = libcalc_bump(id + 1);
    pthread_cleanup_pop(1);
    return (void *)(uintptr_t)res;
}

static int fts_cmp(const FTSENT **a, const FTSENT **b)
{
    return strcmp((*a)->fts_name, (*b)->fts_name);
}

static int g_pie_ctor_ok = 0;

static void mo_put_u32_le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
    p[2] = (unsigned char)((v >> 16) & 0xffU);
    p[3] = (unsigned char)((v >> 24) & 0xffU);
}

static void check_libintl_and_issue8_apis(void)
{
    static const char k0[] = "";
    static const char v0[] =
        "Content-Type: text/plain; charset=UTF-8\n"
        "Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : "
        "n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\n";
    static const char k1[] = "hello";
    static const char v1[] = "bonjour";
    static const char k2[] = "item\0items";
    static const char v2[] = "un\0peu\0beaucoup";
    const struct {
        const char *orig;
        uint32_t olen;
        const char *trans;
        uint32_t tlen;
    } ent[3] = {
        {k0, (uint32_t)(sizeof(k0) - 1U), v0, (uint32_t)(sizeof(v0) - 1U)},
        {k1, (uint32_t)(sizeof(k1) - 1U), v1, (uint32_t)(sizeof(v1) - 1U)},
        {k2, (uint32_t)(sizeof(k2) - 1U), v2, (uint32_t)(sizeof(v2) - 1U)},
    };
    unsigned char buf[512];
    uint32_t pos = 28U + 3U * 8U * 2U;

    if (mkdir("/tmp/loc", 0755) != 0 && errno != EEXIST) err(6, "mkdir /tmp/loc");
    if (mkdir("/tmp/loc/C.UTF-8", 0755) != 0 && errno != EEXIST) err(6, "mkdir C.UTF-8");
    if (mkdir("/tmp/loc/C.UTF-8/LC_MESSAGES", 0755) != 0 && errno != EEXIST) err(6, "mkdir LC_MESSAGES");
    memset(buf, 0, sizeof(buf));
    mo_put_u32_le(buf + 0U, UINT32_C(0x950412de));
    mo_put_u32_le(buf + 8U, 3U);
    mo_put_u32_le(buf + 12U, 28U);
    mo_put_u32_le(buf + 16U, 52U);
    for (uint32_t i = 0; i < 3U; ++i) {
        mo_put_u32_le(buf + 28U + i * 8U, ent[i].olen);
        mo_put_u32_le(buf + 28U + i * 8U + 4U, pos);
        memcpy(buf + pos, ent[i].orig, ent[i].olen + 1U);
        pos += ent[i].olen + 1U;
    }
    for (uint32_t i = 0; i < 3U; ++i) {
        mo_put_u32_le(buf + 52U + i * 8U, ent[i].tlen);
        mo_put_u32_le(buf + 52U + i * 8U + 4U, pos);
        memcpy(buf + pos, ent[i].trans, ent[i].tlen + 1U);
        pos += ent[i].tlen + 1U;
    }
    int fd = open("/tmp/loc/C.UTF-8/LC_MESSAGES/demo.mo", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, buf, pos) != (ssize_t)pos || close(fd) != 0) {
        err(6, "write demo.mo");
    }

    locale_t loc_c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    locale_t loc_u = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0);
    locale_t loc_msg_only = newlocale(LC_MESSAGES_MASK, "C.UTF-8", (locale_t)0);
    locale_t loc_ct_only = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);
    if (loc_c == (locale_t)0 || loc_u == (locale_t)0
        || loc_msg_only == (locale_t)0 || loc_ct_only == (locale_t)0) {
        errx(6, "newlocale failed");
    }
    if (bindtextdomain("demo", "/tmp/loc") == NULL
        || bind_textdomain_codeset("demo", "UTF-8") == NULL
        || strcmp(textdomain("demo"), "demo") != 0) {
        errx(6, "bindtextdomain/textdomain failed");
    }
    if (setlocale(LC_ALL, "C") == NULL || setlocale(LC_CTYPE, "C.UTF-8") == NULL
        || strcmp(gettext("hello"), "hello") != 0) {
        errx(6, "LC_CTYPE isolation failed");
    }
    if (setlocale(LC_ALL, "C") == NULL || setlocale(LC_MESSAGES, "C.UTF-8") == NULL
        || MB_CUR_MAX != 1U || strcmp(gettext("hello"), "bonjour") != 0) {
        errx(6, "LC_MESSAGES-only translation failed");
    }
    if (setlocale(LC_ALL, "C.UTF-8") == NULL) errx(6, "setlocale C.UTF-8");
    errno = EPROTO;
    if (strcmp(gettext("hello"), "bonjour") != 0 || errno != EPROTO
        || strcmp(dgettext("demo", "hello"), "bonjour") != 0 || errno != EPROTO
        || strcmp(dcgettext("demo", "hello", LC_MESSAGES), "bonjour") != 0 || errno != EPROTO
        || strcmp(ngettext("item", "items", 1), "un") != 0 || errno != EPROTO
        || strcmp(dngettext("demo", "item", "other_pl", 2), "peu") != 0 || errno != EPROTO
        || strcmp(dcngettext("demo", "item", "items", 14, LC_MESSAGES), "beaucoup") != 0
        || errno != EPROTO
        || strcmp(gettext_l("hello", loc_c), "hello") != 0
        || strcmp(gettext_l("hello", loc_ct_only), "hello") != 0
        || strcmp(gettext_l("hello", loc_msg_only), "bonjour") != 0
        || strcmp(dgettext_l("demo", "hello", loc_c), "hello") != 0
        || strcmp(dcgettext_l("demo", "hello", LC_MESSAGES, loc_u), "bonjour") != 0
        || strcmp(ngettext_l("item", "items", 2, loc_c), "items") != 0
        || strcmp(dngettext_l("demo", "item", "items", 2, loc_u), "peu") != 0
        || strcmp(dcngettext_l("demo", "item", "items", 1, LC_MESSAGES, loc_u), "un") != 0) {
        errx(6, "libintl translation/plural/errno mismatch");
    }
    errno = ESTALE;
    if (strcmp(dgettext("nonexistent_dom", "raw"), "raw") != 0 || errno != ESTALE) {
        errx(6, "dgettext missing-domain errno mismatch");
    }
    freelocale(loc_c);
    freelocale(loc_u);
    freelocale(loc_msg_only);
    freelocale(loc_ct_only);
    (void)setlocale(LC_ALL, "C");
    (void)unlink("/tmp/loc/C.UTF-8/LC_MESSAGES/demo.mo");
    (void)rmdir("/tmp/loc/C.UTF-8/LC_MESSAGES");
    (void)rmdir("/tmp/loc/C.UTF-8");
    (void)rmdir("/tmp/loc");

    /* Remaining Base <errno.h> macros, psignal/psiginfo, strftime_l, getsubopt, V8, <netdb.h>. */
    static const int errs[] = {
        ETXTBSY, EIDRM, ENOLINK, EPROTO, EMULTIHOP, EBADMSG, ENETRESET, ESTALE, EDQUOT
    };
    for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); ++i) {
        const char *s = strerror(errs[i]);
        if (s == NULL || s[0] == '\0' || strcmp(s, "Unknown error") == 0) {
            errx(6, "strerror missing for errno %d", errs[i]);
        }
    }
    {
        int pfd[2];
        char pbuf[128];
        siginfo_t si;
        if (pipe(pfd) != 0) err(6, "pipe");
        (void)fflush(stderr);
        int save_err = dup(STDERR_FILENO);
        if (save_err < 0) err(6, "dup stderr");
        (void)dup2(pfd[1], STDERR_FILENO);
        (void)close(pfd[1]);
        psignal(SIGUSR1, "psig");
        memset(&si, 0, sizeof(si));
        si.si_signo = SIGTERM;
        psiginfo(&si, "pinfo");
        (void)fflush(stderr);
        (void)dup2(save_err, STDERR_FILENO);
        (void)close(save_err);
        ssize_t n = read(pfd[0], pbuf, sizeof(pbuf) - 1U);
        (void)close(pfd[0]);
        if (n <= 0) errx(6, "psignal read failed");
        pbuf[n] = '\0';
        if (strstr(pbuf, "psig: ") == NULL || strstr(pbuf, "pinfo: ") == NULL) {
            errx(6, "psignal/psiginfo output mismatch");
        }
    }
    {
        locale_t tloc = newlocale(LC_TIME_MASK, "C.UTF-8", (locale_t)0);
        struct tm tv;
        char tbuf[64];
        memset(&tv, 0, sizeof(tv));
        tv.tm_year = 126;
        tv.tm_mon = 11;
        tv.tm_mday = 10;
        if (tloc == (locale_t)0 || strftime_l(tbuf, sizeof(tbuf), "%Y-%m-%d", &tv, tloc) == 0
            || strcmp(tbuf, "2026-12-10") != 0) {
            errx(6, "strftime_l failed");
        }
        freelocale(tloc);
    }
    {
        char *const keys[] = {"ro", "size", NULL};
        char opts[] = "ro,size=64,bad";
        char *p = opts;
        char *v = NULL;
        if (getsubopt(&p, keys, &v) != 0 || v != NULL
            || getsubopt(&p, keys, &v) != 1 || v == NULL || strcmp(v, "64") != 0
            || getsubopt(&p, keys, &v) != -1 || v == NULL || strcmp(v, "bad") != 0) {
            errx(6, "getsubopt failed");
        }
    }
    {
        char cbuf[64];
        if (_POSIX_V8_LP64_OFF64 != 1 || _POSIX_V8_LPBIG_OFFBIG != 1
            || _POSIX_V8_ILP32_OFF32 != -1 || _POSIX_V8_ILP32_OFFBIG != -1
            || sysconf(_SC_V8_LP64_OFF64) != 1 || sysconf(_SC_V8_LPBIG_OFFBIG) != 1
            || sysconf(_SC_V8_ILP32_OFF32) != -1 || sysconf(_SC_V8_ILP32_OFFBIG) != -1
            || confstr(_CS_POSIX_V8_WIDTH_RESTRICTED_ENVS, cbuf, sizeof(cbuf)) == 0
            || strstr(cbuf, "POSIX_V8_LP64_OFF64") == NULL
            || confstr(_CS_POSIX_V8_LP64_OFF64_CFLAGS, cbuf, sizeof(cbuf)) != 1U || cbuf[0] != '\0'
            || confstr(_CS_V8_ENV, cbuf, sizeof(cbuf)) != 1U) {
            errx(6, "POSIX V8 sysconf/confstr mismatch");
        }
        errno = 0;
        if (confstr(_CS_POSIX_V8_ILP32_OFF32_CFLAGS, cbuf, sizeof(cbuf)) != 0 || errno != 0) {
            errx(6, "POSIX V8 ILP32 confstr mismatch");
        }
    }
    {
        struct hostent *he;
        struct netent *ne;
        struct protoent *pe;
        struct servent *se;
        int pcnt = 0;
        int scnt = 0;
        if (IPPORT_RESERVED != 1024) errx(6, "IPPORT_RESERVED mismatch");
        sethostent(0);
        he = gethostent();
        if (he == NULL || strcmp(he->h_name, "localhost") != 0 || gethostent() != NULL) {
            errx(6, "gethostent mismatch");
        }
        endhostent();
        setnetent(0);
        ne = getnetent();
        if (ne == NULL || strcmp(ne->n_name, "loopback") != 0 || getnetent() != NULL
            || getnetbyname("loopback") == NULL || getnetbyaddr(0x7f000000U, AF_INET) == NULL) {
            errx(6, "getnetent mismatch");
        }
        endnetent();
        setprotoent(0);
        while ((pe = getprotoent()) != NULL) {
            if (pe->p_name == NULL) errx(6, "getprotoent null name");
            ++pcnt;
        }
        endprotoent();
        if (pcnt < 3) errx(6, "getprotoent count < 3");
        setservent(0);
        while ((se = getservent()) != NULL) {
            if (se->s_name == NULL || se->s_proto == NULL) errx(6, "getservent null field");
            ++scnt;
        }
        endservent();
        if (scnt < 5) errx(6, "getservent count < 5");
    }
}

__attribute__((constructor))
static void probe_init(void)
{
    if (strcmp(getprogname(), "sysroot_probe") == 0) {
        g_pie_ctor_ok = 1;
    }
}

int main(int argc, char **argv)
{
    int flag_mode = 0;
    const char *tag = "none";
    const struct option opts[] = {
        {"mode", no_argument, &flag_mode, 1},
        {"tag", required_argument, NULL, 't'},
        {NULL, 0, NULL, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "t:", opts, NULL)) != -1) {
        if (c == 't') {
            tag = optarg;
        }
    }

    if (strcmp(getprogname(), "sysroot_probe") != 0 || g_pie_ctor_ok != 1) {
        errx(1, "bad progname/ctor: %s (%d)", getprogname(), g_pie_ctor_ok);
    }
    if (libcalc_ctor_state() != 77) {
        errx(2, "DT_INIT_ARRAY constructor did not run");
    }

    double v = libcalc_eval(4.0);
    if (fabs(v - 5.0) > 1e-6) {
        errx(3, "soft-float libcalc_eval(4.0) mismatch: %.6f", v);
    }

    pthread_t th[3];
    int ids[3] = {0, 1, 2};
    for (int i = 0; i < 3; ++i) {
        if (pthread_create(&th[i], NULL, worker_fn, &ids[i]) != 0) {
            err(4, "pthread_create");
        }
    }
    for (int i = 0; i < 3; ++i) {
        void *ret = NULL;
        if (pthread_join(th[i], &ret) != 0) {
            err(5, "pthread_join");
        }
    }
    int sum = libcalc_bump(0);
    if (sum != 6 || g_cleanup_ran != 3) {
        errx(6, "pthread mutex/cleanup mismatch: sum=%d cln=%d", sum, g_cleanup_ran);
    }

    /* Verify POSIX.1-2024 posix_* and __micros_* header ABI symbols in /lib/ld.so + libc.so. */
    void *aligned_mem = NULL;
    if (posix_memalign(&aligned_mem, 64U, 256U) != 0 || ((uintptr_t)aligned_mem & 63U) != 0U) {
        errx(6, "posix_memalign failed");
    }
    free(aligned_mem);
    if (fesetenv(FE_DFL_ENV) != 0) {
        errx(6, "fesetenv(FE_DFL_ENV) failed");
    }
    posix_spawnattr_t spattr;
    if (posix_spawnattr_init(&spattr) != 0 || posix_spawnattr_destroy(&spattr) != 0) {
        errx(6, "posix_spawnattr failed");
    }

    /* Exercise utimes() (including EINVAL on invalid tv_usec) and utime(). */
    {
        int tfd = open("/tmp/ut_probe", O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (tfd < 0) {
            err(6, "open ut_probe");
        }
        (void)close(tfd);
        struct timeval bad_tv[2] = {{1700000000, 1000000}, {1700000000, 0}};
        errno = 0;
        if (utimes("/tmp/ut_probe", bad_tv) != -1 || errno != EINVAL) {
            errx(6, "utimes invalid tv_usec did not return EINVAL");
        }
        struct timeval good_tv[2] = {{1700000100, 500000}, {1700000200, 250000}};
        struct stat ust;
        if (utimes("/tmp/ut_probe", good_tv) != 0 || stat("/tmp/ut_probe", &ust) != 0
            || ust.st_mtime != 1700000200) {
            errx(6, "utimes failed to update mtime");
        }
        struct utimbuf tb = {.actime = 1700000300, .modtime = 1700000400};
        if (utime("/tmp/ut_probe", &tb) != 0 || stat("/tmp/ut_probe", &ust) != 0
            || ust.st_mtime != 1700000400) {
            errx(6, "utime failed to update mtime");
        }
        (void)unlink("/tmp/ut_probe");
    }

    /* Exercise BSD/NetBSD ABI symbols: SA_RESTART + siginterrupt, F_MAXFD, setmode/getmode, signals, sysctl. */
    {
        struct sigaction sa_chk;
        struct sigaction sa_cur;
        struct sigaction sa_old;

        memset(&sa_chk, 0, sizeof(sa_chk));
        sa_chk.sa_handler = on_usr1;
        sa_chk.sa_flags = SA_RESTART;
        if (sigaction(SIGUSR1, &sa_chk, &sa_old) != 0) {
            err(6, "sigaction(SIGUSR1, SA_RESTART)");
        }
        if (siginterrupt(SIGUSR1, 1) != 0 || sigaction(SIGUSR1, NULL, &sa_cur) != 0
            || (sa_cur.sa_flags & SA_RESTART) != 0) {
            errx(6, "siginterrupt(SIGUSR1, 1) did not clear SA_RESTART");
        }
        if (siginterrupt(SIGUSR1, 0) != 0 || sigaction(SIGUSR1, NULL, &sa_cur) != 0
            || (sa_cur.sa_flags & SA_RESTART) == 0) {
            errx(6, "siginterrupt(SIGUSR1, 0) did not set SA_RESTART");
        }
        {
            int rp[2];
            char ch = 0;
            pid_t parent = getpid();
            if (pipe(rp) != 0) err(6, "pipe sa_restart");
            g_usr1_hits = 0;
            pid_t chld = fork();
            if (chld < 0) err(6, "fork sa_restart");
            if (chld == 0) {
                (void)close(rp[0]);
                (void)kill(parent, SIGUSR1);
                (void)write(rp[1], "R", 1U);
                (void)close(rp[1]);
                _exit(0);
            }
            (void)close(rp[1]);
            ssize_t rn = read(rp[0], &ch, 1U);
            (void)close(rp[0]);
            int wst = 0;
            if (waitpid(chld, &wst, 0) != chld || !WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
                errx(6, "sa_restart child wait failed");
            }
            if (rn != 1 || ch != 'R' || g_usr1_hits < 1) {
                errx(6, "SA_RESTART read failed: rn=%ld ch=%d hits=%d", (long)rn, (int)ch, (int)g_usr1_hits);
            }
        }
        /* Verify mixed non-SA_RESTART (SIGUSR2) + nested SA_RESTART (SIGUSR1) still returns EINTR. */
        {
            struct sigaction sa_nr;
            struct sigaction sa_nr_old;
            int rp[2];
            int dp[2];
            char ch = 0;
            pid_t parent = getpid();

            memset(&sa_nr, 0, sizeof(sa_nr));
            sa_nr.sa_handler = on_usr2_nested;
            sa_nr.sa_flags = 0;
            if (sigaction(SIGUSR2, &sa_nr, &sa_nr_old) != 0) err(6, "sigaction(SIGUSR2)");
            if (pipe(rp) != 0 || pipe(dp) != 0) err(6, "pipe non-restart");
            g_usr1_hits = 0;
            g_usr2_hits = 0;
            pid_t chld = fork();
            if (chld < 0) err(6, "fork non-restart");
            if (chld == 0) {
                char dch = 0;
                (void)close(rp[0]);
                (void)close(dp[1]);
                (void)fcntl(dp[0], F_SETFL, O_NONBLOCK);
                for (;;) {
                    (void)kill(parent, SIGUSR2);
                    ssize_t dn = read(dp[0], &dch, 1U);
                    if (dn == 0 || dn > 0) {
                        break;
                    }
                    (void)sched_yield();
                }
                (void)close(dp[0]);
                (void)close(rp[1]);
                _exit(0);
            }
            (void)close(rp[1]);
            (void)close(dp[0]);
            errno = 0;
            ssize_t rn = read(rp[0], &ch, 1U);
            int rerr = errno;
            (void)close(dp[1]);
            (void)close(rp[0]);
            sa_nr.sa_handler = SIG_IGN;
            (void)sigaction(SIGUSR2, &sa_nr, NULL);
            int wst = 0;
            if (waitpid(chld, &wst, 0) != chld || !WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
                errx(6, "non-restart child wait failed");
            }
            (void)sigaction(SIGUSR2, &sa_nr_old, NULL);
            if (rn != -1 || rerr != EINTR || g_usr2_hits < 1 || g_usr1_hits < 1) {
                errx(6, "mixed SA_RESTART read failed: rn=%ld errno=%d u2=%d u1=%d",
                     (long)rn, rerr, (int)g_usr2_hits, (int)g_usr1_hits);
            }
        }
        (void)sigaction(SIGUSR1, &sa_old, NULL);
        /* Verify _POSIX_VDISABLE consistency, TCSASOFT masking, and relative statvfs("run"). */
        {
            struct termios tio;
            if (_POSIX_VDISABLE != 0) {
                errx(6, "_POSIX_VDISABLE mismatch: %d", (int)_POSIX_VDISABLE);
            }
            if (tcgetattr(STDIN_FILENO, &tio) != 0 || tcsetattr(STDIN_FILENO, TCSANOW | TCSASOFT, &tio) != 0) {
                err(6, "tcsetattr(TCSANOW | TCSASOFT)");
            }
            struct statvfs sv_rel;
            if (chdir("/") != 0 || statvfs("run", &sv_rel) != 0 || strcmp(sv_rel.f_mntonname, "/run") != 0
                || strcmp(sv_rel.f_fstypename, "tmpfs") != 0) {
                errx(6, "relative statvfs(run) mismatch: on=%s type=%s", sv_rel.f_mntonname, sv_rel.f_fstypename);
            }
            struct timeval bad_tv[2] = { { 100, 1000000 }, { 100, 0 } };
            errno = 0;
            if (futimes(STDOUT_FILENO, bad_tv) != -1 || errno != EINVAL) {
                errx(6, "futimes invalid tv_usec did not return EINVAL");
            }
            bad_tv[0].tv_usec = -1;
            errno = 0;
            if (lutimes("/dev/null", bad_tv) != -1 || errno != EINVAL) {
                errx(6, "lutimes negative tv_usec did not return EINVAL");
            }
        }
        errno = 0;
        if (siginterrupt(999, 1) != -1 || errno != EINVAL) {
            errx(6, "siginterrupt(999, 1) did not return EINVAL");
        }
        if (fcntl(0, F_MAXFD) < 2) {
            errx(6, "fcntl(F_MAXFD) failed");
        }
        mode_t old_um = umask(0022);
        void *mset = setmode("=rx");
        if (mset == NULL || getmode(mset, 0777) != 0555) {
            errx(6, "setmode/getmode =rx mismatch");
        }
        free(mset);
        (void)umask(old_um);
        if (signalnumber("TERM") != SIGTERM || signalnumber("9") != 0 || signalnumber("RTMIN") != 32) {
            errx(6, "signalnumber mismatch");
        }
        int mib[2] = {CTL_USER, USER_CS_PATH};
        char cspath[64] = {0};
        size_t cslen = sizeof(cspath);
        if (sysctl(mib, 2U, cspath, &cslen, NULL, 0U) != 0 || strstr(cspath, "/bin") == NULL) {
            errx(6, "sysctl(USER_CS_PATH) failed");
        }
    }

    /* Exercise M21.4a fixes: LC_C_LOCALE, SIGINFO default-ignore/sig2str, atomic lchmod. */
    {
        if (setlocale(LC_ALL, "C.UTF-8") == NULL || strcmp(nl_langinfo(CODESET), "UTF-8") != 0) {
            errx(6, "setlocale(C.UTF-8) failed");
        }
        if (strcmp(nl_langinfo_l(CODESET, LC_C_LOCALE), "US-ASCII") != 0) {
            errx(6, "nl_langinfo_l(CODESET, LC_C_LOCALE) did not return US-ASCII");
        }
        locale_t dup_c = duplocale(LC_C_LOCALE);
        if (dup_c == (locale_t)0 || strcmp(nl_langinfo_l(CODESET, dup_c), "US-ASCII") != 0) {
            errx(6, "duplocale(LC_C_LOCALE) failed");
        }
        locale_t prev_loc = uselocale(LC_C_LOCALE);
        if (prev_loc == (locale_t)0 || strcmp(nl_langinfo(CODESET), "US-ASCII") != 0) {
            errx(6, "uselocale(LC_C_LOCALE) failed");
        }
        if (uselocale(prev_loc) == (locale_t)0 || strcmp(nl_langinfo(CODESET), "UTF-8") != 0) {
            errx(6, "uselocale(prev_loc) restore failed");
        }
        freelocale(dup_c);
        (void)setlocale(LC_ALL, "C");

        char sname[32] = {0};
        int snum = 0;
        if (sig2str(SIGINFO, sname) != 0 || strcmp(sname, "INFO") != 0
            || str2sig("INFO", &snum) != 0 || snum != SIGINFO) {
            errx(6, "sig2str/str2sig SIGINFO mismatch");
        }
        if (kill(getpid(), SIGINFO) != 0) {
            errx(6, "kill(SIGINFO) failed");
        }

        int lfd = open("/tmp/lch_tgt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (lfd < 0) {
            err(6, "open lch_tgt");
        }
        (void)close(lfd);
        (void)unlink("/tmp/lch_lnk");
        if (symlink("/tmp/lch_tgt", "/tmp/lch_lnk") != 0) {
            err(6, "symlink lch_lnk");
        }
        errno = 0;
        struct stat lst;
        if (lchmod("/tmp/lch_lnk", 0600) != -1 || errno != EOPNOTSUPP
            || stat("/tmp/lch_tgt", &lst) != 0 || (lst.st_mode & 0777) != 0644) {
            errx(6, "lchmod on symlink must fail with EOPNOTSUPP and preserve target mode");
        }
        if (lchmod("/tmp/lch_tgt", 0640) != 0 || stat("/tmp/lch_tgt", &lst) != 0
            || (lst.st_mode & 0777) != 0640) {
            errx(6, "lchmod on regular file failed");
        }
        (void)unlink("/tmp/lch_lnk");
        (void)unlink("/tmp/lch_tgt");
    }

    check_libintl_and_issue8_apis();

    void *h = dlopen("/lib/libcalc.so", RTLD_NOW);
    if (h == NULL) {
        errx(7, "dlopen failed: %s", dlerror());
    }
    typedef double (*eval_fn)(double);
    eval_fn fn = (eval_fn)dlsym(h, "libcalc_eval");
    if (fn == NULL || fabs(fn(0.0) - 3.0) > 1e-6) {
        errx(8, "dlsym libcalc_eval failed");
    }
    (void)dlclose(h);

    /* BSD queue, strlcpy/strlcat, asprintf, strtonum, errx via fork */
    TAILQ_HEAD(ih, item) q = TAILQ_HEAD_INITIALIZER(q);
    struct item a = {.v = 10}, b = {.v = 20};
    TAILQ_INSERT_TAIL(&q, &a, link);
    TAILQ_INSERT_TAIL(&q, &b, link);
    int qsum = 0;
    struct item *it;
    TAILQ_FOREACH(it, &q, link) {
        qsum += it->v;
    }

    char *msg = NULL;
    if (asprintf(&msg, "tag=%s mode=%d q=%d", tag, flag_mode, qsum) < 0 || msg == NULL) {
        errx(9, "asprintf failed");
    }
    const char *numerr = NULL;
    long long n = strtonum("1234", 0, 5000, &numerr);
    if (numerr != NULL || n != 1234) {
        errx(10, "strtonum failed");
    }

    /* Walk /persist via fts_open/fts_read */
    char pdir[] = "/persist";
    char *roots[] = {pdir, NULL};
    FTS *fts = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, fts_cmp);
    if (fts == NULL) {
        err(11, "fts_open");
    }
    int fts_entries = 0;
    while (fts_read(fts) != NULL) {
        ++fts_entries;
    }
    (void)fts_close(fts);

    /* Verify errx exit code + stderr GOT relocation in child */
    pid_t pid = fork();
    if (pid < 0) {
        err(12, "fork");
    }
    if (pid == 0) {
        errx(EX_USAGE, "child_check");
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != EX_USAGE) {
        errx(13, "child errx status mismatch");
    }

    printf(
        "SYSROOT_PROBE_OK %s eval=%.1f sum=%d fts=%d n=%lld\n",
        msg, v, sum, fts_entries, n
    );
    free(msg);
    return 0;
}
"""


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--sysroot", required=True, type=Path)
    parser.add_argument("--ports-work-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parent.parent
    cc = args.sysroot / "bin" / "micros-rv64-cc"
    if not cc.is_file():
        raise RuntimeError(f"missing cross-compiler wrapper: {cc}")

    with tempfile.TemporaryDirectory(prefix="micros-sysroot-pie-") as tmp:
        root_tmp = Path(tmp)
        src_dir = root_tmp / "src"
        src_dir.mkdir()
        lib_src = src_dir / "libcalc.c"
        app_src = src_dir / "sysroot_probe.c"
        lib_obj = src_dir / "libcalc.o"
        app_obj = src_dir / "sysroot_probe.o"
        lib_so = src_dir / "libcalc.so"
        app_bin = src_dir / "sysroot_probe"
        lib_src.write_text(LIBCALC_C, encoding="ascii")
        app_src.write_text(PROBE_C, encoding="ascii")

        # Verify ADR-0259 ABI guard rejects hardware FPU, vector, RV64E, and non-PIE flags.
        for bad_flag in (
            "-mabi=lp64d", "-mabi=lp64e", "-march=rv64gc", "-march=rv64imac_zfh",
            "-march=rv64imacv", "-march=rv64e", "-static", "-no-pie",
        ):
            bad = subprocess.run(
                [str(cc), bad_flag, "-c", str(lib_src), "-o", str(lib_obj)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            if bad.returncode == 0:
                raise RuntimeError(f"micros-rv64-cc accepted forbidden flag {bad_flag!r}")

        # Verify query flags and two-argument flags (-idirafter, -z).
        sr = subprocess.run([str(cc), "-print-sysroot"], stdout=subprocess.PIPE, text=True, check=True)
        if Path(sr.stdout.strip()).resolve() != args.sysroot.resolve():
            raise RuntimeError(f"unexpected -print-sysroot output: {sr.stdout!r}")

        # Exercise real upstream two-step compile/link (-c -fPIC -> -shared, -c -> -rdynamic PIE).
        subprocess.run(
            [
                str(cc), "-O2", "-Wall", "-Wextra", "-Werror", "-fPIC",
                "-idirafter", str(src_dir), "-c", str(lib_src), "-o", str(lib_obj),
            ],
            check=True,
        )
        subprocess.run(
            [
                str(cc), "-shared", "-Wl,-soname,libcalc.so", "-z", "noexecstack",
                str(lib_obj), "-lm", "-lpthread", "-o", str(lib_so),
            ],
            check=True,
        )
        subprocess.run(
            [str(cc), "-O2", "-Wall", "-Wextra", "-Werror", "-c", str(app_src), "-o", str(app_obj)],
            check=True,
        )
        subprocess.run(
            [
                str(cc), "-rdynamic", "-z", "noexecstack", str(app_obj),
                f"-L{src_dir}", "-lcalc", "-lm", "-lpthread", "-ldl",
                "-o", str(app_bin),
            ],
            check=True,
        )

        # Build standalone NetBSD 10 native ext2 root image seeded with upstream Clang/LLD RV64 binaries.
        disk = root_tmp / "ext2-root.img"
        extra_disk = root_tmp / "extra.img"
        extra_disk.write_bytes(b"\x00" * (1024 * 1024))
        share_dir = root_tmp / "share"
        share_dir.mkdir()
        work_dir = args.ports_work_dir.resolve()
        cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
        cache_dir = Path(cache_override).resolve() if cache_override else (work_dir / "cache")

        build_netbsd_os_image.build_netbsd_os_image(
            repo_root=repo_root,
            sysroot=args.sysroot.resolve(),
            app_dir=args.build_dir.resolve() / "applications",
            work_dir=work_dir,
            cache_dir=cache_dir,
            output=disk,
            size_mb=64,
            inode_count=8192,
            jobs=max(1, min(4, os.cpu_count() or 2)),
            extra_files=(
                ("/lib/libcalc.so", lib_so, 0o755),
                ("/bin/sysroot_probe", app_bin, 0o755),
            ),
        )

        argv_run = build_smoke_argv(args, disk, PASS)
        argv_run.extend((
            "--memory", "256M",
            "--smp", "4",
            "--virtio-blk-extra", str(extra_disk),
            "--virtio-net", "peer",
            "--virtio-rng",
            "--virtio-9p", f"hostshare:{share_dir}",
            "--report-transcript",
            "--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1",
        ))
        commands = (
            (
                "/lib/ld.so --list /bin/sysroot_probe | grep -q 'libcalc.so' && echo LDSO_LIST_OK",
                ("LDSO_LIST_OK",),
            ),
            (
                "/bin/sysroot_probe --mode --tag clang18 2>/tmp/err.log && grep -q 'sysroot_probe: child_check' /tmp/err.log && rm -f /tmp/err.log && echo PIE_RUN_OK",
                ("SYSROOT_PROBE_OK tag=clang18 mode=1 q=30 eval=5.0 sum=6 fts=2 n=1234", "PIE_RUN_OK"),
            ),
            ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
            ("exit", (PASS,)),
        )
        for command, lines in commands:
            if len(command.encode("ascii")) > 254:
                raise ValueError(f"command exceeds 254-byte canonical TTY limit: {len(command)}")
            argv_run.extend((
                "--serial-input-step-trigger", "# ",
                "--serial-input-step-hex", (command + "\r").encode("ascii").hex(),
                "--exact-transcript-line", "# " + command,
            ))
            for line in lines:
                argv_run.append(f"--exact-transcript-line={line}")

        rc = qemu_smoke_cli.main(argv_run)
        if rc != 0:
            return rc
        verify_host_ext2(disk, {})
        print("# host ext2 verification (sysroot PIE): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
