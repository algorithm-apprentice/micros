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

    /* 6. Security & correctness regression tests (Findings 1-9). */
    /* 6a. passwd -l / -u on '*'-locked accounts must NOT produce '!*' or unlock them. */
    {
        struct au_sp_tab sp = {0};
        CHECK(au_sp_load(&sp, true));
        CHECK(au_sp_set(&sp, "root", "*") && au_sp_save(&sp));
        au_sp_free(&sp);
    }
    char *av_pw_lr[] = {"passwd", "-l", "root", NULL};
    char *av_pw_ur[] = {"passwd", "-u", "root", NULL};
    char *av_pw_sr[] = {"passwd", "-S", "root", NULL};
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_lr, NULL, out, sizeof(out)) == 0);
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_ur, NULL, out, sizeof(out)) != 0);
    CHECK(run_with_io(au_cmd_passwd, 3, av_pw_sr, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "root L\n") == 0);

    /* 6b. Reject trailing slash, '.', UINT32_MAX uid/gid, and protected/shared homes. */
    char *av_bad_tr[] = {"useradd", "-d", "/etc/", "badtr", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_bad_tr, NULL, out, sizeof(out)) != 0);
    char *av_bad_dot[] = {"useradd", "-d", "/etc/.", "baddot", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_bad_dot, NULL, out, sizeof(out)) != 0);
    char *av_bad_uid[] = {"useradd", "-u", "4294967295", "baduid", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_bad_uid, NULL, out, sizeof(out)) != 0);
    char *av_bad_gid[] = {"groupadd", "-g", "4294967295", "badgid", NULL};
    CHECK(run_with_io(au_cmd_groupadd, 4, av_bad_gid, NULL, out, sizeof(out)) != 0);

    /* Shared home directory must NOT be removed by userdel -r. */
    char shared_h[256];
    snprintf(shared_h, sizeof(shared_h), "%s/shared_home", dir);
    char *av_sh1[] = {"useradd", "-m", "-d", shared_h, "sh1", NULL};
    char *av_sh2[] = {"useradd", "-d", shared_h, "sh2", NULL};
    CHECK(run_with_io(au_cmd_useradd, 5, av_sh1, NULL, out, sizeof(out)) == 0);
    CHECK(run_with_io(au_cmd_useradd, 4, av_sh2, NULL, out, sizeof(out)) == 0);
    char *av_del_sh1[] = {"userdel", "-r", "sh1", NULL};
    CHECK(run_with_io(au_cmd_userdel, 3, av_del_sh1, NULL, out, sizeof(out)) != 0);
    CHECK(stat(shared_h, &st) == 0 && S_ISDIR(st.st_mode));
    char *av_del_sh2[] = {"userdel", "-r", "sh2", NULL};
    CHECK(run_with_io(au_cmd_userdel, 3, av_del_sh2, NULL, out, sizeof(out)) == 0);
    CHECK(stat(shared_h, &st) != 0);

    /* Protected system subpath home (e.g. /etc/foo) must NOT be removed by userdel -r. */
    char *av_prot[] = {"useradd", "-d", "/etc/nonexistent_sub", "protu", NULL};
    CHECK(run_with_io(au_cmd_useradd, 4, av_prot, NULL, out, sizeof(out)) == 0);
    char *av_del_prot[] = {"userdel", "-r", "protu", NULL};
    CHECK(run_with_io(au_cmd_userdel, 3, av_del_prot, NULL, out, sizeof(out)) != 0);

    /* 6c. au_collect_user_gids respects NGROUPS cap without overflowing or duplicating. */
    {
        gid_t gids[8];
        for (int g = 0; g < 10; ++g) {
            char gn[16];
            snprintf(gn, sizeof(gn), "grp%d", g);
            char *av_ga[] = {"groupadd", gn, NULL};
            CHECK(run_with_io(au_cmd_groupadd, 2, av_ga, NULL, out, sizeof(out)) == 0);
        }
        char *av_ug[] = {"useradd", "-G", "grp0,grp1,grp2,grp3,grp4,grp5,grp6,grp7,grp8,grp9", "manyg", NULL};
        CHECK(run_with_io(au_cmd_useradd, 4, av_ug, NULL, out, sizeof(out)) == 0);
        size_t ng = au_collect_user_gids(1000U, "manyg", gids, 8U);
        CHECK(ng == 8U && gids[0] == 1000U);
        char *av_del_mg[] = {"userdel", "manyg", NULL};
        CHECK(run_with_io(au_cmd_userdel, 2, av_del_mg, NULL, out, sizeof(out)) == 0);
    }

    /* 6d. Malformed /etc/passwd line must cause au_pw_load() to fail closed (never drop/truncate). */
    char bad_pw[256];
    snprintf(bad_pw, sizeof(bad_pw), "%s/bad_passwd", dir);
    CHECK(write_text(bad_pw, "root:x:0:0:root:/:/bin/sh\ncorrupt_line_without_colons\n", 0644));
    au_test_set_paths(bad_pw, spath, gpath);
    struct au_pw_tab bad_tab = {0};
    CHECK(!au_pw_load(&bad_tab));
    au_test_set_paths(ppath, spath, gpath);
    (void)unlink(bad_pw);

    char lpath[256];
    snprintf(lpath, sizeof(lpath), "%s/.pwd.lock", dir);
    (void)unlink(lpath);
    (void)unlink(ppath);
    (void)unlink(spath);
    (void)unlink(gpath);
    return 0;
}

static int test_sudo_and_visudo(const char *dir)
{
    char ppath[256], spath[256], gpath[256], sudopath[256], badpath[256], cmdpath[256];
    char alice_hash[AU_HASH_MAX];
    FILE *f;

    snprintf(ppath, sizeof(ppath), "%s/passwd2", dir);
    snprintf(spath, sizeof(spath), "%s/shadow2", dir);
    snprintf(gpath, sizeof(gpath), "%s/group2", dir);
    snprintf(sudopath, sizeof(sudopath), "%s/sudoers", dir);
    snprintf(badpath, sizeof(badpath), "%s/sudoers.bad", dir);
    snprintf(cmdpath, sizeof(cmdpath), "%s/mytool", dir);

    au_test_set_paths(ppath, spath, gpath);
    au_test_set_sudoers_path(sudopath);
    au_test_set_uids(0U, 0U);

    CHECK(au_hash_password("alicepw", alice_hash, sizeof(alice_hash)));
    f = fopen(ppath, "w"); CHECK(f != NULL);
    fprintf(f, "root:x:0:0:root:/:/bin/sh\nalice:x:1000:1000:Alice:/home/alice:/bin/sh\nbob:x:1001:1001:Bob:/home/bob:/bin/sh\n");
    fclose(f);
    f = fopen(spath, "w"); CHECK(f != NULL);
    fprintf(f, "root:!:0:0:99999:7:::\nalice:%s:0:0:99999:7:::\nbob:!:0:0:99999:7:::\n", alice_hash);
    fclose(f);
    f = fopen(gpath, "w"); CHECK(f != NULL);
    fprintf(f, "root:x:0:root\ndev:x:1000:alice\nwheel:x:10:\nbob:x:1001:bob\n");
    fclose(f);
    f = fopen(cmdpath, "w"); CHECK(f != NULL);
    fputs("#!/bin/sh\n", f);
    fclose(f);
    CHECK(chmod(cmdpath, 0755) == 0);

    /* Valid sudoers: root ALL, %dev NOPASSWD on cmdpath hello, alice ALL (needs password) */
    f = fopen(sudopath, "w"); CHECK(f != NULL);
    fprintf(
        f,
        "# test sudoers\n"
        "Defaults secure_path=\"/sbin:/bin\"\n"
        "root ALL=(ALL:ALL) ALL\n"
        "%%dev ALL=(root) NOPASSWD: %s hello\n"
        "alice ALL=(root) %s world\n",
        cmdpath, cmdpath
    );
    fclose(f);
    CHECK(chmod(sudopath, 0440) == 0);

    /* 1. visudo -c accepts valid 0440 sudoers */
    {
        char *av[] = {"visudo", "-c", "-q", "-f", sudopath, NULL};
        CHECK(au_cmd_visudo(5, av) == 0);
    }
    /* 2. visudo -c rejects insecure mode 0644 */
    CHECK(chmod(sudopath, 0644) == 0);
    {
        char *av[] = {"visudo", "-c", "-q", "-f", sudopath, NULL};
        CHECK(au_cmd_visudo(5, av) != 0);
    }
    CHECK(chmod(sudopath, 0440) == 0);
    /* 3. visudo -c rejects syntax error */
    f = fopen(badpath, "w"); CHECK(f != NULL);
    fprintf(f, "alice BAD_SYNTAX_NO_EQUALS\n");
    fclose(f);
    CHECK(chmod(badpath, 0440) == 0);
    {
        char *av[] = {"visudo", "-c", "-q", "-f", badpath, NULL};
        CHECK(au_cmd_visudo(5, av) != 0);
    }

    /* 4. sudo as alice (ruid=1000, euid=0): NOPASSWD rule allows cmdpath hello with -n */
    au_test_set_uids(1000U, 0U);
    {
        char *av[] = {"sudo", "-n", cmdpath, "hello", NULL};
        CHECK(au_cmd_sudo(4, av) == 0);
    }
    /* 5. sudo -n fails on rule requiring password (cmdpath world) */
    {
        char *av[] = {"sudo", "-n", cmdpath, "world", NULL};
        CHECK(au_cmd_sudo(4, av) != 0);
    }
    /* 6. sudo denies unlisted arguments (cmdpath evil) */
    {
        char *av[] = {"sudo", "-n", cmdpath, "evil", NULL};
        CHECK(au_cmd_sudo(4, av) != 0);
    }
    /* 6b. Finding 3 regression: oversized argument MUST fail closed (no silent truncation bypass!) */
    {
        char big_arg[540];
        memset(big_arg, 'A', sizeof(big_arg) - 1U);
        big_arg[sizeof(big_arg) - 1U] = '\0';
        char *av[] = {"sudo", "-n", cmdpath, "hello", big_arg, "/etc/shadow", NULL};
        CHECK(au_cmd_sudo(6, av) != 0);
    }
    /* 6c. Finding 8c regression: sudo -E rejected on restricted single-command rule! */
    {
        char *av[] = {"sudo", "-n", "-E", cmdpath, "hello", NULL};
        CHECK(au_cmd_sudo(5, av) != 0);
    }
    /* 6d. Finding 8a regression: symlinked sudoers rejected via O_NOFOLLOW! */
    {
        char sympath[256];
        snprintf(sympath, sizeof(sympath), "%s/sudoers.sym", dir);
        CHECK(symlink(sudopath, sympath) == 0);
        char *av[] = {"visudo", "-c", "-q", "-f", sympath, NULL};
        CHECK(au_cmd_visudo(5, av) != 0);
        (void)unlink(sympath);
    }
    /* 7. sudo denies unlisted user bob */
    au_test_set_uids(1001U, 0U);
    {
        char *av[] = {"sudo", "-n", cmdpath, "hello", NULL};
        CHECK(au_cmd_sudo(4, av) != 0);
    }
    /* 8. sudo refuses to run if euid != 0 (simulating NO_NEW_PRIVS / MS_NOSUID!) */
    au_test_set_uids(1000U, 1000U);
    {
        char *av[] = {"sudo", "-n", cmdpath, "hello", NULL};
        CHECK(au_cmd_sudo(4, av) != 0);
    }

    (void)unlink(ppath); (void)unlink(spath); (void)unlink(gpath);
    (void)unlink(sudopath); (void)unlink(badpath); (void)unlink(cmdpath);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_au_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_account_lifecycle_and_auth(dir) != 0) rc = 1;
    else if (test_sudo_and_visudo(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_auth_utils_test: PASS\n");
    return 0;
}
