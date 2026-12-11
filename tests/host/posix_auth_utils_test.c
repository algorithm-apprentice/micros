#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include "user/posix_auth_utils/au_core.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static bool write_text(const char *path, const char *s, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);

    if (fd < 0) return false;
    size_t len = strlen(s);
    bool ok = (write(fd, s, len) == (ssize_t)len);
    (void)fchmod(fd, mode);
    if (close(fd) != 0) ok = false;
    return ok;
}

static int run_with_io(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *stdin_text,
    char *out_buf,
    size_t out_cap
)
{
    char in_tmpl[] = "/tmp/micros_au_in_XXXXXX";
    char out_tmpl[] = "/tmp/micros_au_out_XXXXXX";
    int in_fd = -1;
    int out_fd = mkstemp(out_tmpl);

    if (out_fd < 0) return -1;
    (void)unlink(out_tmpl);
    if (stdin_text != NULL) {
        in_fd = mkstemp(in_tmpl);
        if (in_fd < 0) { close(out_fd); return -1; }
        (void)unlink(in_tmpl);
        size_t slen = strlen(stdin_text);
        if (slen > 0U && write(in_fd, stdin_text, slen) != (ssize_t)slen) {
            close(in_fd); close(out_fd); return -1;
        }
        (void)lseek(in_fd, 0, SEEK_SET);
    }

    fflush(stdout);
    int saved_out = dup(STDOUT_FILENO);
    int saved_in = in_fd >= 0 ? dup(STDIN_FILENO) : -1;

    (void)dup2(out_fd, STDOUT_FILENO);
    if (in_fd >= 0) {
        (void)dup2(in_fd, STDIN_FILENO);
        close(in_fd);
    }
    int rc = fn(argc, argv);
    fflush(stdout);

    (void)dup2(saved_out, STDOUT_FILENO);
    close(saved_out);
    if (saved_in >= 0) {
        (void)dup2(saved_in, STDIN_FILENO);
        close(saved_in);
    }
    if (out_buf != NULL && out_cap > 0U) {
        (void)lseek(out_fd, 0, SEEK_SET);
        size_t tot = 0U;
        while (tot + 1U < out_cap) {
            ssize_t n = read(out_fd, out_buf + tot, out_cap - 1U - tot);
            if (n <= 0) break;
            tot += (size_t)n;
        }
        out_buf[tot] = '\0';
    }
    close(out_fd);
    return rc;
}

static int test_account_lifecycle_and_auth(const char *dir)
{
    char ppath[256], spath[256], gpath[256], home_a[256], home_b[256], out[1024];

    snprintf(ppath, sizeof(ppath), "%s/passwd", dir);
    snprintf(spath, sizeof(spath), "%s/shadow", dir);
    snprintf(gpath, sizeof(gpath), "%s/group", dir);
    snprintf(home_a, sizeof(home_a), "%s/home_alice", dir);
    snprintf(home_b, sizeof(home_b), "%s/home_bob", dir);

    CHECK(write_text(ppath, "root:x:0:0:root:/:/bin/sh\n", 0644));
    CHECK(write_text(spath, "root:!:0:0:99999:7:::\n", 0600));
    CHECK(write_text(gpath, "root:x:0:root\n", 0644));

    au_test_set_paths(ppath, spath, gpath);
    au_test_set_uids(0U, 0U);

    /* 1. groupadd: auto GID (1000) + explicit GID (2000) + duplicate rejection. */
    char *av_g1[] = {"groupadd", "dev", NULL};
    CHECK(run_with_io(au_cmd_groupadd, 2, av_g1, NULL, out, sizeof(out)) == 0);
    char *av_g2[] = {"groupadd", "-g", "2000", "wheel", NULL};
    CHECK(run_with_io(au_cmd_groupadd, 4, av_g2, NULL, out, sizeof(out)) == 0);
    CHECK(run_with_io(au_cmd_groupadd, 2, av_g1, NULL, out, sizeof(out)) != 0);
    char *av_gdup[] = {"groupadd", "-g", "2000", "dup", NULL};
    CHECK(run_with_io(au_cmd_groupadd, 4, av_gdup, NULL, out, sizeof(out)) != 0);

    /* 2. useradd: create alice with primary dev, supplementary wheel, and home dir. */
    char *av_u1[] = {
        "useradd", "-m", "-g", "dev", "-G", "wheel", "-d", home_a, "-s", "/bin/sh", "-c", "Alice", "alice", NULL
    };
    CHECK(run_with_io(au_cmd_useradd, 13, av_u1, NULL, out, sizeof(out)) == 0);
    struct stat st;
    CHECK(stat(home_a, &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(stat(spath, &st) == 0 && (st.st_mode & 0777U) == 0600U);

    /* Verify alice starts locked in shadow and cannot authenticate yet. */
    char *av_pws[] = {"passwd", "-S", "alice", NULL};
    CHECK(run_with_io(au_cmd_passwd, 3, av_pws, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "alice L\n") == 0);
    CHECK(!au_verify_password("alice", ""));
    CHECK(!au_verify_password("alice", "anything"));

    /* 3. Root sets alice password -> fresh $5$ SHA-256 hash in 0600 shadow. */
    char *av_pw_set[] = {"passwd", "alice", NULL};
    CHECK(run_with_io(au_cmd_passwd, 2, av_pw_set, "secret1\nwrong\n", out, sizeof(out)) != 0);
    CHECK(run_with_io(au_cmd_passwd, 2, av_pw_set, "secret1\nsecret1\n", out, sizeof(out)) == 0);
    CHECK(stat(spath, &st) == 0 && (st.st_mode & 0777U) == 0600U);
    CHECK(au_verify_password("alice", "secret1"));
    CHECK(!au_verify_password("alice", "secret2"));

    /* Two hashes of identical password must use distinct random salts from /dev/urandom. */
    char h1[AU_HASH_MAX], h2[AU_HASH_MAX];
    CHECK(au_hash_password("same_pw", h1, sizeof(h1)));
    CHECK(au_hash_password("same_pw", h2, sizeof(h2)));
    CHECK(strncmp(h1, "$5$", 3U) == 0 && strncmp(h2, "$5$", 3U) == 0);
    CHECK(strcmp(h1, h2) != 0);

    /* 4. Non-root (ruid=1000, setuid euid=0) privilege boundaries. */
    au_test_set_uids(1000U, 0U);
    /* Non-root cannot run admin applets or login even with euid==0! */
    char *av_u2[] = {"useradd", "-d", home_b, "bob", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_u2, NULL, out, sizeof(out)) != 0);
    char *av_g3[] = {"groupadd", "evilgrp", NULL};
    CHECK(run_with_io(au_cmd_groupadd, 2, av_g3, NULL, out, sizeof(out)) != 0);
    char *av_ud_bad[] = {"userdel", "alice", NULL};
    CHECK(run_with_io(au_cmd_userdel, 2, av_ud_bad, NULL, out, sizeof(out)) != 0);
    char *av_lg_bad[] = {"login", "-f", "root", NULL};
    CHECK(run_with_io(au_cmd_login, 3, av_lg_bad, NULL, out, sizeof(out)) != 0);
    /* Non-root cannot lock/unlock or change root's password. */
    char *av_pw_root[] = {"passwd", "root", NULL};
    CHECK(run_with_io(au_cmd_passwd, 2, av_pw_root, "x\nx\n", out, sizeof(out)) != 0);
    char *av_pw_l[] = {"passwd", "-l", "alice", NULL};
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_l, NULL, out, sizeof(out)) != 0);
    /* Non-root CAN change own password after verifying current password. */
    char *av_pw_self[] = {"passwd", NULL};
    CHECK(run_with_io(au_cmd_passwd, 1, av_pw_self, "wrongold\nsecret2\nsecret2\n", out, sizeof(out)) != 0);
    CHECK(run_with_io(au_cmd_passwd, 1, av_pw_self, "secret1\nsecret2\nsecret2\n", out, sizeof(out)) == 0);
    CHECK(!au_verify_password("alice", "secret1"));
    CHECK(au_verify_password("alice", "secret2"));

    /* Non-root su checks password and rejects -s shell override. */
    char *av_su_s[] = {"su", "-s", "/bin/sh", "alice", NULL};
    CHECK(run_with_io(au_cmd_su, 4, av_su_s, "secret2\n", out, sizeof(out)) != 0);
    char *av_su_a[] = {"su", "alice", NULL};
    CHECK(run_with_io(au_cmd_su, 2, av_su_a, "wrongpw\n", out, sizeof(out)) != 0);
    CHECK(run_with_io(au_cmd_su, 2, av_su_a, "secret2\n", out, sizeof(out)) == 0);

    /* 5. Back to root: lock/unlock, login authentication, injection rejection, userdel -r. */
    au_test_set_uids(0U, 0U);
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_l, NULL, out, sizeof(out)) == 0);
    CHECK(!au_verify_password("alice", "secret2"));
    CHECK(run_with_io(au_cmd_passwd, 3, av_pws, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "alice L\n") == 0);

    char *av_pw_u[] = {"passwd", "-u", "alice", NULL};
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_u, NULL, out, sizeof(out)) == 0);
    CHECK(au_verify_password("alice", "secret2"));
    CHECK(run_with_io(au_cmd_passwd, 3, av_pws, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "alice P\n") == 0);

    /* login verifies password cleanly. */
    char *av_lg[] = {"login", "alice", NULL};
    CHECK(run_with_io(au_cmd_login, 2, av_lg, "wrong\n", out, sizeof(out)) != 0);
    CHECK(run_with_io(au_cmd_login, 2, av_lg, "secret2\n", out, sizeof(out)) == 0);

    /* Injection / bad-field rejection. */
    char *av_bad1[] = {"useradd", "bad:name", NULL};
    CHECK(run_with_io(au_cmd_useradd, 2, av_bad1, NULL, out, sizeof(out)) != 0);
    char *av_bad2[] = {"useradd", "-c", "a:b", "bob", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_bad2, NULL, out, sizeof(out)) != 0);
    char *av_bad3[] = {"useradd", "-d", "/home/../etc", "bob", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_bad3, NULL, out, sizeof(out)) != 0);
    char *av_bad4[] = {"userdel", "root", NULL};
    CHECK(run_with_io(au_cmd_userdel, 2, av_bad4, NULL, out, sizeof(out)) != 0);

    /* userdel -r removes passwd, shadow, group membership, and home directory tree. */
    char subf[300];
    snprintf(subf, sizeof(subf), "%s/note.txt", home_a);
    CHECK(write_text(subf, "hi\n", 0644));
    char *av_del[] = {"userdel", "-r", "alice", NULL};
    CHECK(run_with_io(au_cmd_userdel, 3, av_del, NULL, out, sizeof(out)) == 0);
    CHECK(stat(home_a, &st) != 0);
    CHECK(!au_verify_password("alice", "secret2"));

    struct au_gr_tab gr = {0};
    CHECK(au_gr_load(&gr));
    struct au_gr_rec *wg = au_gr_find_name(&gr, "wheel");
    CHECK(wg != NULL && !au_gr_has_member(wg, "alice"));
    au_gr_free(&gr);

    (void)unlink(ppath);
    (void)unlink(spath);
    (void)unlink(gpath);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_au_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_account_lifecycle_and_auth(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_auth_utils_test: PASS\n");
    return 0;
}
