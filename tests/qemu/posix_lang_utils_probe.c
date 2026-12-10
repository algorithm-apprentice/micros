#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <locale.h>
#include <netdb.h>
#include <nl_types.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static __attribute__((noinline)) int run_cmd(
    char *const *argv,
    const char *in_data,
    size_t in_len,
    char *out_buf,
    size_t out_cap,
    int *exit_code_out
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    pid_t pid;
    int st = 0;
    size_t off = 0;

    if (in_data != NULL && pipe(in_p) != 0) return -1;
    if (pipe(out_p) != 0) {
        if (in_p[0] >= 0) { (void)close(in_p[0]); (void)close(in_p[1]); }
        return -1;
    }
    if (in_data != NULL && in_len > 0) {
        if (write(in_p[1], in_data, in_len) != (ssize_t)in_len) {
            (void)close(in_p[0]); (void)close(in_p[1]);
            (void)close(out_p[0]); (void)close(out_p[1]);
            return -1;
        }
        (void)close(in_p[1]);
        in_p[1] = -1;
    } else if (in_p[1] >= 0) {
        (void)close(in_p[1]);
        in_p[1] = -1;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        if (in_p[0] >= 0) (void)close(in_p[0]);
        (void)close(out_p[0]); (void)close(out_p[1]);
        return -1;
    }
    if (pid == 0) {
        if (in_p[0] >= 0) {
            (void)dup2(in_p[0], STDIN_FILENO);
            (void)close(in_p[0]);
        }
        (void)close(out_p[0]);
        (void)dup2(out_p[1], STDOUT_FILENO);
        (void)close(out_p[1]);
        (void)execv(argv[0], argv);
        _exit(127);
    }
    if (in_p[0] >= 0) (void)close(in_p[0]);
    (void)close(out_p[1]);
    while (out_buf != NULL && out_cap > 1U && off + 1U < out_cap) {
        ssize_t r = read(out_p[0], out_buf + off, out_cap - 1U - off);
        if (r <= 0) break;
        off += (size_t)r;
    }
    if (out_buf != NULL && out_cap > 0) out_buf[off] = '\0';
    (void)close(out_p[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st)) return -1;
    *exit_code_out = WEXITSTATUS(st);
    return 0;
}

static int fail(const char *step)
{
    (void)printf("MICROS_POSIX_LANG_UTILS_PROBE_FAIL step=%s\n", step);
    (void)fflush(stdout);
    return 1;
}

static int write_file_str(const char *path, const char *data)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t n = strlen(data);

    if (fd < 0) return -1;
    if (n > 0 && write(fd, data, n) != (ssize_t)n) {
        (void)close(fd);
        return -1;
    }
    return close(fd);
}

static __attribute__((noinline)) int check_msg_utils_and_libintl(char *out)
{
    int rc = -1;

    /* 4. xgettext + msgfmt + gettext/ngettext utilities + <libintl.h> */
    if (write_file_str(
            "/etc/xg_in.c",
            "/* NOTE: hi */\n"
            "const char *a = gettext(\"hello\");\n"
            "const char *b = ngettext(\"item\", \"items\", n);\n"
        ) != 0) {
        return fail("xg_write");
    }
    {
        char *av[] = {"/bin/lutils", "xgettext", "-cNOTE:", "-o", "/etc/xg.po", "/etc/xg_in.c", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return fail("xg_exec");
        FILE *fp = fopen("/etc/xg.po", "rb");
        if (fp == NULL) return fail("xg_open");
        size_t n = fread(out, 1, 1023U, fp);
        out[n] = '\0';
        (void)fclose(fp);
        if (strstr(out, "#. NOTE: hi\n") == NULL || strstr(out, "msgid \"hello\"") == NULL
            || strstr(out, "msgid_plural \"items\"") == NULL) {
            return fail("xg_out");
        }
    }
    (void)unlink("/etc/xg_in.c");
    (void)unlink("/etc/xg.po");

    if (mkdir("/etc/loc", 0755) != 0 && errno != EEXIST) return fail("loc_mkdir1");
    if (mkdir("/etc/loc/C.UTF-8", 0755) != 0 && errno != EEXIST) return fail("loc_mkdir2");
    if (mkdir("/etc/loc/C.UTF-8/LC_MESSAGES", 0755) != 0 && errno != EEXIST) return fail("loc_mkdir3");
    if (write_file_str(
            "/etc/demo.po",
            "msgid \"\"\n"
            "msgstr \"\"\n"
            "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
            "\"Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : \"\n"
            "\"n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\\n\"\n"
            "\n"
            "msgid \"hello\"\n"
            "msgstr \"bonjour\"\n"
            "\n"
            "msgid \"line1\\nline2\"\n"
            "msgstr \"C:\\\\new\"\n"
            "\n"
            "msgid \"item\"\n"
            "msgid_plural \"items\"\n"
            "msgstr[0] \"un\"\n"
            "msgstr[1] \"peu\"\n"
            "msgstr[2] \"beaucoup\"\n"
        ) != 0) {
        return fail("po_write");
    }
    {
        char *av[] = {
            "/bin/lutils", "msgfmt", "-o", "/etc/loc/C.UTF-8/LC_MESSAGES/demo.mo", "/etc/demo.po", NULL
        };
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return fail("mf_exec");
    }
    (void)unlink("/etc/demo.po");

    /* Live gettext/ngettext utilities in C.UTF-8, LC_MESSAGES-only, -e pre-lookup, and C */
    (void)setenv("TEXTDOMAIN", "demo", 1);
    (void)setenv("TEXTDOMAINDIR", "/etc/loc", 1);
    (void)setenv("LC_ALL", "C.UTF-8", 1);
    {
        char *av1[] = {"/bin/lutils", "gettext", "hello", NULL};
        char *av2[] = {"/bin/lutils", "ngettext", "item", "items", "3", NULL};
        char *av3[] = {"/bin/lutils", "ngettext", "item", "items", "11", NULL};
        char *av4[] = {"/bin/lutils", "gettext", "-e", "line1\\nline2", NULL};
        if (run_cmd(av1, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "bonjour") != 0) {
            return fail("gt_utf8");
        }
        if (run_cmd(av2, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "peu") != 0) {
            return fail("ngt_few");
        }
        if (run_cmd(av3, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "beaucoup") != 0) {
            return fail("ngt_many");
        }
        /* -e expands escapes BEFORE lookup and emits translation backslash verbatim */
        if (run_cmd(av4, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "C:\\new") != 0) {
            return fail("gt_esc_prelookup");
        }
    }
    /* LC_MESSAGES-only env var translates without LC_ALL or LC_CTYPE */
    (void)unsetenv("LC_ALL");
    (void)unsetenv("LANG");
    (void)setenv("LC_CTYPE", "C", 1);
    (void)setenv("LC_MESSAGES", "C.UTF-8", 1);
    {
        char *av1[] = {"/bin/lutils", "gettext", "hello", NULL};
        if (run_cmd(av1, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "bonjour") != 0) {
            return fail("gt_lc_messages_only");
        }
    }
    (void)unsetenv("LC_MESSAGES");
    (void)unsetenv("LC_CTYPE");
    (void)setenv("LC_ALL", "C", 1);
    {
        char *av1[] = {"/bin/lutils", "gettext", "hello", NULL};
        if (run_cmd(av1, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "hello") != 0) {
            return fail("gt_c");
        }
    }

    /* Direct C <libintl.h> + per-category LC_MESSAGES vs LC_CTYPE + *_l + lifetime + errno */
    {
        locale_t loc_c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
        locale_t loc_u = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0);
        locale_t loc_msg_only = newlocale(LC_MESSAGES_MASK, "C.UTF-8", (locale_t)0);
        locale_t loc_ct_only = newlocale(LC_CTYPE_MASK, "C.UTF-8", (locale_t)0);

        if (loc_c == (locale_t)0 || loc_u == (locale_t)0
            || loc_msg_only == (locale_t)0 || loc_ct_only == (locale_t)0) {
            return fail("li_newloc");
        }
        if (bindtextdomain("demo", "/etc/loc") == NULL) return fail("li_bind");
        if (bind_textdomain_codeset("demo", "UTF-8") == NULL) return fail("li_codeset");
        if (strcmp(textdomain("demo"), "demo") != 0) return fail("li_textdom");

        /* Per-category isolation: LC_CTYPE=C.UTF-8 alone must NOT translate LC_MESSAGES */
        if (setlocale(LC_ALL, "C") == NULL || setlocale(LC_CTYPE, "C.UTF-8") == NULL) {
            return fail("li_set_ct");
        }
        if (strcmp(gettext("hello"), "hello") != 0) return fail("li_ct_no_trans");
        /* LC_MESSAGES=C.UTF-8 alone MUST translate while LC_CTYPE stays C */
        if (setlocale(LC_ALL, "C") == NULL || setlocale(LC_MESSAGES, "C.UTF-8") == NULL) {
            return fail("li_set_msg");
        }
        if (MB_CUR_MAX != 1U || strcmp(gettext("hello"), "bonjour") != 0) return fail("li_msg_only");
        /* Mixed LC_ALL query/restore round-trip */
        {
            const char *saved = setlocale(LC_ALL, NULL);
            char mix_copy[64];

            if (saved == NULL || strlen(saved) >= sizeof(mix_copy)) return fail("li_mix_get");
            strcpy(mix_copy, saved);
            if (setlocale(LC_ALL, "C") == NULL || strcmp(gettext("hello"), "hello") != 0) {
                return fail("li_mix_c");
            }
            if (setlocale(LC_ALL, mix_copy) == NULL || strcmp(gettext("hello"), "bonjour") != 0) {
                return fail("li_mix_restore");
            }
        }

        if (setlocale(LC_ALL, "C.UTF-8") == NULL) return fail("li_setloc");
        errno = EPROTO;
        if (strcmp(gettext("hello"), "bonjour") != 0 || errno != EPROTO) return fail("li_gt");
        if (strcmp(dgettext("demo", "hello"), "bonjour") != 0 || errno != EPROTO) return fail("li_dgt");
        if (strcmp(dcgettext("demo", "hello", LC_MESSAGES), "bonjour") != 0 || errno != EPROTO) {
            return fail("li_dcgt");
        }
        if (strcmp(ngettext("item", "items", 1), "un") != 0 || errno != EPROTO) return fail("li_ngt1");
        if (strcmp(dngettext("demo", "item", "other_pl", 2), "peu") != 0 || errno != EPROTO) {
            return fail("li_dngt2");
        }
        if (strcmp(dcngettext("demo", "item", "items", 14, LC_MESSAGES), "beaucoup") != 0
            || errno != EPROTO) {
            return fail("li_dcngt14");
        }
        /* *_l respects per-category locale_t even when global locale differs */
        if (strcmp(gettext_l("hello", loc_c), "hello") != 0) return fail("li_gt_lc");
        if (strcmp(gettext_l("hello", loc_ct_only), "hello") != 0) return fail("li_gt_lct");
        if (strcmp(gettext_l("hello", loc_msg_only), "bonjour") != 0) return fail("li_gt_lmsg");
        if (strcmp(dgettext_l("demo", "hello", loc_c), "hello") != 0) return fail("li_dgt_lc");
        if (strcmp(dcgettext_l("demo", "hello", LC_MESSAGES, loc_u), "bonjour") != 0) {
            return fail("li_dcgt_lu");
        }
        if (strcmp(ngettext_l("item", "items", 2, loc_c), "items") != 0) return fail("li_ngt_lc");
        if (strcmp(dngettext_l("demo", "item", "items", 2, loc_u), "peu") != 0) {
            return fail("li_dngt_lu");
        }
        if (strcmp(dcngettext_l("demo", "item", "items", 1, LC_MESSAGES, loc_u), "un") != 0) {
            return fail("li_dcngt_lu");
        }
        /* Lifetime check: returned pointer stays valid after loading 10 distinct .mo catalogs */
        {
            const char *pinned;
            char prev_path[64] = "/etc/loc/C.UTF-8/LC_MESSAGES/demo.mo";

            for (int d = 1; d <= 9; ++d) {
                char dname[16];

                (void)snprintf(dname, sizeof(dname), "d%d", d);
                if (bindtextdomain(dname, "/etc/loc") == NULL) return fail("li_pin_bind");
            }
            pinned = dgettext("demo", "hello");
            for (int d = 1; d <= 9; ++d) {
                char dname[16];
                char cur_path[64];

                (void)snprintf(dname, sizeof(dname), "d%d", d);
                (void)snprintf(cur_path, sizeof(cur_path), "/etc/loc/C.UTF-8/LC_MESSAGES/d%d.mo", d);
                if (rename(prev_path, cur_path) != 0) return fail("li_pin_mv");
                if (strcmp(dgettext(dname, "hello"), "bonjour") != 0) return fail("li_pin_load");
                strcpy(prev_path, cur_path);
            }
            if (rename(prev_path, "/etc/loc/C.UTF-8/LC_MESSAGES/demo.mo") != 0) {
                return fail("li_pin_mvback");
            }
            if (strcmp(pinned, "bonjour") != 0) return fail("li_pin_uaf");
        }
        /* Missing domain preserves errno */
        errno = ESTALE;
        if (strcmp(dgettext("nonexistent_dom", "raw"), "raw") != 0 || errno != ESTALE) {
            return fail("li_errno_miss");
        }
        freelocale(loc_c);
        freelocale(loc_u);
        freelocale(loc_msg_only);
        freelocale(loc_ct_only);
        (void)setlocale(LC_ALL, "C");
    }

    (void)unlink("/etc/loc/C.UTF-8/LC_MESSAGES/demo.mo");
    (void)rmdir("/etc/loc/C.UTF-8/LC_MESSAGES");
    (void)rmdir("/etc/loc/C.UTF-8");
    (void)rmdir("/etc/loc");

    /* 5. gencat -> catopen / catgets / catclose */
    if (write_file_str(
            "/etc/gc1.msg",
            "$quote \"\n$set 1\n1 \"ok\\t1\"\n2 \"bye\"\n$set 2\n1 \"drop\"\n"
        ) != 0) {
        return fail("gc_w1");
    }
    {
        char *av1[] = {"/bin/lutils", "gencat", "/etc/demo.cat", "/etc/gc1.msg", NULL};
        if (run_cmd(av1, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return fail("gc_exec1");
    }
    (void)unlink("/etc/gc1.msg");
    if (write_file_str("/etc/gc2.msg", "$set 1\n2\n$delset 2\n") != 0) return fail("gc_w2");
    {
        char *av2[] = {"/bin/lutils", "gencat", "/etc/demo.cat", "/etc/gc2.msg", NULL};
        if (run_cmd(av2, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return fail("gc_exec2");
        nl_catd cd = catopen("/etc/demo.cat", 0);
        if (cd == (nl_catd)-1) return fail("gc_catopen");
        if (strcmp(catgets(cd, 1, 1, "DEF"), "ok\t1") != 0) return fail("gc_get1");
        if (strcmp(catgets(cd, 1, 2, "DEF"), "DEF") != 0) return fail("gc_get2");
        if (strcmp(catgets(cd, 2, 1, "DEF"), "DEF") != 0) return fail("gc_get3");
        if (catclose(cd) != 0) return fail("gc_close");
    }
    (void)unlink("/etc/gc2.msg");
    (void)unlink("/etc/demo.cat");
    return 0;
}

static __attribute__((noinline)) int check_nyi16_libc_apis(void)
{
    /* 6. Remaining Base <errno.h> constants + strerror() */
    static const int errs[] = {
        ETXTBSY, EIDRM, ENOLINK, EPROTO, EMULTIHOP, EBADMSG, ENETRESET, ESTALE, EDQUOT
    };
    for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); ++i) {
        const char *s = strerror(errs[i]);
        if (s == NULL || s[0] == '\0' || strcmp(s, "Unknown error") == 0) {
            return fail("errno_str");
        }
    }

    /* 7. psignal() & psiginfo() */
    {
        int pfd[2];
        int save_err;
        char buf[128];
        ssize_t n;
        siginfo_t si;

        if (pipe(pfd) != 0) return fail("psig_pipe");
        (void)fflush(stderr);
        save_err = dup(STDERR_FILENO);
        (void)dup2(pfd[1], STDERR_FILENO);
        (void)close(pfd[1]);
        psignal(SIGUSR1, "psig");
        memset(&si, 0, sizeof(si));
        si.si_signo = SIGTERM;
        psiginfo(&si, "pinfo");
        (void)fflush(stderr);
        (void)dup2(save_err, STDERR_FILENO);
        (void)close(save_err);
        n = read(pfd[0], buf, sizeof(buf) - 1U);
        (void)close(pfd[0]);
        if (n <= 0) return fail("psig_read");
        buf[n] = '\0';
        if (strstr(buf, "psig: ") == NULL || strstr(buf, "pinfo: ") == NULL) {
            return fail("psig_out");
        }
    }

    /* 8. strftime_l() */
    {
        locale_t loc = newlocale(LC_TIME_MASK, "C.UTF-8", (locale_t)0);
        struct tm tm_val;
        char tbuf[64];

        if (loc == (locale_t)0) return fail("stfl_loc");
        memset(&tm_val, 0, sizeof(tm_val));
        tm_val.tm_year = 126;
        tm_val.tm_mon = 11;
        tm_val.tm_mday = 10;
        if (strftime_l(tbuf, sizeof(tbuf), "%Y-%m-%d", &tm_val, loc) == 0
            || strcmp(tbuf, "2026-12-10") != 0) {
            freelocale(loc);
            return fail("stfl_val");
        }
        freelocale(loc);
    }

    /* 9. getsubopt() */
    {
        char *const keys[] = {"ro", "size", NULL};
        char opts[] = "ro,size=64,bad";
        char *p = opts;
        char *v = NULL;

        if (getsubopt(&p, keys, &v) != 0 || v != NULL) return fail("gso_1");
        if (getsubopt(&p, keys, &v) != 1 || v == NULL || strcmp(v, "64") != 0) return fail("gso_2");
        if (getsubopt(&p, keys, &v) != -1 || v == NULL || strcmp(v, "bad") != 0) return fail("gso_3");
    }

    /* 10. _POSIX_V8_*, _SC_V8_*, _CS_POSIX_V8_*, _CS_V8_ENV */
    {
        char cbuf[64];

        if (_POSIX_V8_LP64_OFF64 != 1 || _POSIX_V8_LPBIG_OFFBIG != 1
            || _POSIX_V8_ILP32_OFF32 != -1 || _POSIX_V8_ILP32_OFFBIG != -1) {
            return fail("v8_macros");
        }
        if (sysconf(_SC_V8_LP64_OFF64) != 1 || sysconf(_SC_V8_LPBIG_OFFBIG) != 1
            || sysconf(_SC_V8_ILP32_OFF32) != -1 || sysconf(_SC_V8_ILP32_OFFBIG) != -1) {
            return fail("v8_sysconf");
        }
        if (confstr(_CS_POSIX_V8_WIDTH_RESTRICTED_ENVS, cbuf, sizeof(cbuf)) == 0
            || strstr(cbuf, "POSIX_V8_LP64_OFF64") == NULL) {
            return fail("v8_cs_envs");
        }
        if (confstr(_CS_POSIX_V8_LP64_OFF64_CFLAGS, cbuf, sizeof(cbuf)) != 1U || cbuf[0] != '\0') {
            return fail("v8_cs_lp64");
        }
        if (confstr(_CS_V8_ENV, cbuf, sizeof(cbuf)) != 1U) return fail("v8_cs_env");
        errno = 0;
        if (confstr(_CS_POSIX_V8_ILP32_OFF32_CFLAGS, cbuf, sizeof(cbuf)) != 0 || errno != 0) {
            return fail("v8_cs_ilp32");
        }
    }

    /* 11. <netdb.h> IPPORT_RESERVED + host/net/proto/serv database iterators */
    {
        struct hostent *he;
        struct netent *ne;
        struct protoent *pe;
        struct servent *se;
        int pcnt = 0;
        int scnt = 0;

        if (IPPORT_RESERVED != 1024) return fail("ndb_port");
        sethostent(0);
        he = gethostent();
        if (he == NULL || strcmp(he->h_name, "localhost") != 0 || gethostent() != NULL) {
            return fail("ndb_host");
        }
        endhostent();

        setnetent(0);
        ne = getnetent();
        if (ne == NULL || strcmp(ne->n_name, "loopback") != 0 || getnetent() != NULL) {
            return fail("ndb_net");
        }
        if (getnetbyname("loopback") == NULL || getnetbyaddr(0x7f000000U, AF_INET) == NULL) {
            return fail("ndb_net_by");
        }
        endnetent();

        setprotoent(0);
        while ((pe = getprotoent()) != NULL) {
            if (pe->p_name == NULL) return fail("ndb_proto");
            ++pcnt;
        }
        endprotoent();
        if (pcnt < 3) return fail("ndb_proto_cnt");

        setservent(0);
        while ((se = getservent()) != NULL) {
            if (se->s_name == NULL || se->s_proto == NULL) return fail("ndb_serv");
            ++scnt;
        }
        endservent();
        if (scnt < 5) return fail("ndb_serv_cnt");
    }
    return 0;
}

int main(void)
{
    char *out = (char *)malloc(1024U);
    int rc = -1;

    if (out == NULL) return fail("oom");

    /* 1. ed: append, substitute backref, move, join, undo, write, reopen, g/v */
    {
        char *av1[] = {"/bin/lutils", "ed", "-s", "/etc/ed_tmp", NULL};
        const char *sc1 =
            "a\nalpha one\nbeta two\ngamma three\n.\n"
            "2s/\\([a-z]*\\) two/TWO-\\1/\n"
            "3m1\n2,3j\nu\n1,$p\nw\nq\n";
        if (run_cmd(av1, sc1, strlen(sc1), out, 1024U, &rc) != 0 || rc != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_write");
        }
        if (strcmp(out, "alpha one\ngamma three\nTWO-beta\n") != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_out1");
        }
        const char *sc2 = "=\ng/gamma/d\nv/alpha/s/TWO/2/\n1,$n\nQ\n";
        if (run_cmd(av1, sc2, strlen(sc2), out, 1024U, &rc) != 0 || rc != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_reopen");
        }
        (void)unlink("/etc/ed_tmp");
        if (strcmp(out, "3\n1\talpha one\n2\t2-beta\n") != 0) {
            free(out);
            return fail("ed_out2");
        }
    }

    /* 2. bc: arbitrary precision, functions, recursion, arrays, -l math lib */
    {
        char *av1[] = {"/bin/lutils", "bc", NULL};
        const char *sc1 =
            "2^100\n"
            "scale=6; sqrt(2)\n"
            "define f(n){auto r; if(n<=1) return(1); r=n*f(n-1); return(r);}\n"
            "scale=0; f(20)\n"
            "ibase=16; FF+1\n";
        if (run_cmd(av1, sc1, strlen(sc1), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("bc_exec");
        }
        if (strcmp(out, "1267650600228229401496703205376\n1.414213\n2432902008176640000\n256\n") != 0) {
            free(out);
            return fail("bc_out");
        }
        char *av2[] = {"/bin/lutils", "bc", "-l", NULL};
        const char *sc2 = "scale=8; 4*a(1)\nscale=6; e(1)\nscale=6; j(0,1)\n";
        if (run_cmd(av2, sc2, strlen(sc2), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("bc_math");
        }
        if (strncmp(out, "3.1415926", 9) != 0 || strstr(out, "2.71828") == NULL || strstr(out, ".765197") == NULL) {
            free(out);
            return fail("bc_math_out");
        }
    }

    /* 3. m4: macros, shift recursion, eval, divert, m4wrap, -D */
    {
        char *av[] = {"/bin/lutils", "m4", "-DCLI=ok", NULL};
        const char *sc =
            "define(`JOIN', `ifelse(`$#', `1', `$1', `$1:JOIN(shift($@))')')dnl\n"
            "JOIN(`a', `b', `c') eval(2+3*4) CLI\n"
            "divert(1)END\n"
            "divert(0)START\n";
        if (run_cmd(av, sc, strlen(sc), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("m4_exec");
        }
        if (strcmp(out, "a:b:c 14 ok\nSTART\nEND\n") != 0) {
            free(out);
            return fail("m4_out");
        }
    }

    if (check_msg_utils_and_libintl(out) != 0) {
        free(out);
        return 1;
    }
    if (check_nyi16_libc_apis() != 0) {
        free(out);
        return 1;
    }

    free(out);
    (void)puts("MICROS_POSIX_LANG_UTILS_PROBE_PASS");
    (void)fflush(stdout);
    return 0;
}
