#include "user/posix_auth_utils/au_core.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

/* ---------- passwd ---------- */

static int passwd_ensure_shadow_marker(struct au_pw_tab *pw, struct au_pw_rec *pr)
{
    if (strcmp(pr->passwd, "x") == 0) {
        return 0;
    }
    char *xp = strdup("x");
    if (xp == NULL) {
        return 1;
    }
    free(pr->passwd);
    pr->passwd = xp;
    if (!au_pw_save(pw)) {
        (void)fprintf(stderr, "passwd: failed updating passwd database\n");
        return 1;
    }
    return 0;
}

static int passwd_change_secret(const char *uname, uid_t ruid)
{
    char old_pw[AU_PASS_MAX];
    char new_pw1[AU_PASS_MAX];
    char new_pw2[AU_PASS_MAX];
    char new_hash[AU_HASH_MAX];
    int rc = 0;

    memset(old_pw, 0, sizeof(old_pw));
    memset(new_pw1, 0, sizeof(new_pw1));
    memset(new_pw2, 0, sizeof(new_pw2));
    memset(new_hash, 0, sizeof(new_hash));

    /* Collect all interactive prompts BEFORE acquiring the database lock. */
    if (ruid != 0U) {
        if (au_read_line(STDIN_FILENO, old_pw, sizeof(old_pw), true, "Current password: ") < 0
            || !au_verify_password(uname, old_pw)) {
            (void)fprintf(stderr, "passwd: authentication failure\n");
            rc = 1;
        }
    }
    if (rc == 0) {
        int n1 = au_read_line(STDIN_FILENO, new_pw1, sizeof(new_pw1), true, "New password: ");
        int n2 = n1 > 0
            ? au_read_line(STDIN_FILENO, new_pw2, sizeof(new_pw2), true, "Retype new password: ")
            : -1;

        if (n1 <= 0 || n2 <= 0) {
            (void)fprintf(stderr, "passwd: invalid or empty password\n");
            rc = 1;
        } else if (!au_ct_eq(new_pw1, new_pw2)) {
            (void)fprintf(stderr, "passwd: passwords do not match\n");
            rc = 1;
        } else if (!au_hash_password(new_pw1, new_hash, sizeof(new_hash))) {
            (void)fprintf(stderr, "passwd: password hashing failed\n");
            rc = 1;
        }
    }
    au_zero_mem(new_pw1, sizeof(new_pw1));
    au_zero_mem(new_pw2, sizeof(new_pw2));

    if (rc == 0) {
        int lfd = au_db_lock();
        if (lfd < 0) {
            (void)fprintf(stderr, "passwd: cannot lock account database\n");
            rc = 1;
        } else {
            /* Reload fresh databases under lock and re-verify caller credentials to prevent TOCTOU. */
            struct au_pw_tab pw = {0};
            struct au_sp_tab sp = {0};

            if (!au_pw_load(&pw) || !au_sp_load(&sp, true)) {
                (void)fprintf(stderr, "passwd: cannot read account databases\n");
                rc = 1;
            } else {
                struct au_pw_rec *pr = au_pw_find_name(&pw, uname);
                if (pr == NULL || (ruid != 0U && pr->uid != (uint32_t)ruid)) {
                    (void)fprintf(stderr, "passwd: account changed or removed\n");
                    rc = 1;
                } else if (ruid != 0U && !au_verify_password(pr->name, old_pw)) {
                    (void)fprintf(stderr, "passwd: authentication failure\n");
                    rc = 1;
                } else if (!au_sp_set(&sp, pr->name, new_hash) || !au_sp_save(&sp)) {
                    (void)fprintf(stderr, "passwd: failed updating shadow database\n");
                    rc = 1;
                } else {
                    rc = passwd_ensure_shadow_marker(&pw, pr);
                }
            }
            au_sp_free(&sp);
            au_pw_free(&pw);
            au_db_unlock(lfd);
        }
    }
    au_zero_mem(old_pw, sizeof(old_pw));
    au_zero_mem(new_hash, sizeof(new_hash));
    return rc;
}

static int passwd_lock_unlock(const char *uname, bool do_lock)
{
    int lfd = au_db_lock();

    if (lfd < 0) {
        (void)fprintf(stderr, "passwd: cannot lock account database\n");
        return 1;
    }
    struct au_pw_tab pw = {0};
    struct au_sp_tab sp = {0};
    int rc = 1;

    if (!au_pw_load(&pw) || !au_sp_load(&sp, true)) {
        (void)fprintf(stderr, "passwd: cannot read account databases\n");
        goto done;
    }
    struct au_pw_rec *pr = au_pw_find_name(&pw, uname);

    if (pr == NULL) {
        (void)fprintf(stderr, "passwd: unknown user '%s'\n", uname);
        goto done;
    }
    struct au_sp_rec *sr = au_sp_find_name(&sp, pr->name);
    const char *cur_hash = sr != NULL ? sr->hash : (strcmp(pr->passwd, "x") == 0 ? "!" : pr->passwd);

    if (do_lock) {
        char locked[AU_HASH_MAX];
        int n = 0;

        if (cur_hash != NULL && (cur_hash[0] == '!' || cur_hash[0] == '*')) {
            n = snprintf(locked, sizeof(locked), "%s", cur_hash);
        } else {
            n = snprintf(locked, sizeof(locked), "!%s", cur_hash != NULL ? cur_hash : "");
        }
        if (n < 0 || (size_t)n >= sizeof(locked)) {
            (void)fprintf(stderr, "passwd: hash too long to lock safely\n");
            au_zero_mem(locked, sizeof(locked));
            goto done;
        }
        if (!au_sp_set(&sp, pr->name, locked) || !au_sp_save(&sp)) {
            (void)fprintf(stderr, "passwd: failed updating shadow database\n");
            au_zero_mem(locked, sizeof(locked));
            goto done;
        }
        au_zero_mem(locked, sizeof(locked));
        rc = passwd_ensure_shadow_marker(&pw, pr);
    } else {
        if (cur_hash == NULL || cur_hash[0] != '!'
            || cur_hash[1] == '\0' || cur_hash[1] == '!' || cur_hash[1] == '*') {
            (void)fprintf(stderr, "passwd: cannot unlock account without a password hash\n");
            goto done;
        }
        if (!au_sp_set(&sp, pr->name, cur_hash + 1) || !au_sp_save(&sp)) {
            (void)fprintf(stderr, "passwd: failed updating shadow database\n");
            goto done;
        }
        rc = passwd_ensure_shadow_marker(&pw, pr);
    }

done:
    au_sp_free(&sp);
    au_pw_free(&pw);
    au_db_unlock(lfd);
    return rc;
}

int au_cmd_passwd(int argc, char **argv)
{
    bool opt_l = false, opt_u = false, opt_S = false;
    const char *target_user = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-l") == 0) opt_l = true;
        else if (strcmp(argv[i], "-u") == 0) opt_u = true;
        else if (strcmp(argv[i], "-S") == 0) opt_S = true;
        else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            (void)fprintf(stderr, "passwd: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (target_user == NULL) {
            target_user = argv[i];
        } else {
            (void)fprintf(stderr, "usage: passwd [-l|-u|-S] [user]\n");
            return 1;
        }
    }
    if ((opt_l ? 1 : 0) + (opt_u ? 1 : 0) + (opt_S ? 1 : 0) > 1) {
        (void)fprintf(stderr, "passwd: -l, -u, and -S are mutually exclusive\n");
        return 1;
    }

    uid_t ruid = au_real_uid();
    struct au_pw_tab pw = {0};

    if (!au_pw_load(&pw)) {
        (void)fprintf(stderr, "passwd: cannot read passwd database\n");
        return 1;
    }

    struct au_pw_rec *pr = target_user == NULL
        ? au_pw_find_uid(&pw, (uint32_t)ruid)
        : au_pw_find_name(&pw, target_user);

    if (pr == NULL) {
        if (target_user == NULL) {
            (void)fprintf(stderr, "passwd: unknown uid %u\n", (unsigned)ruid);
        } else {
            (void)fprintf(stderr, "passwd: unknown user '%s'\n", target_user);
        }
        au_pw_free(&pw);
        return 1;
    }
    if (ruid != 0U && (opt_l || opt_u || opt_S || pr->uid != (uint32_t)ruid)) {
        (void)fprintf(stderr, "passwd: permission denied\n");
        au_pw_free(&pw);
        return 1;
    }
    if (au_eff_uid() != 0U) {
        (void)fprintf(stderr, "passwd: root privilege required\n");
        au_pw_free(&pw);
        return 1;
    }

    char uname[AU_NAME_MAX + 1];
    (void)snprintf(uname, sizeof(uname), "%s", pr->name);

    if (opt_S) {
        struct au_sp_tab sp = {0};
        if (!au_sp_load(&sp, true)) {
            (void)fprintf(stderr, "passwd: cannot read shadow database\n");
            au_pw_free(&pw);
            return 1;
        }
        struct au_sp_rec *sr = au_sp_find_name(&sp, pr->name);
        const char *cur_hash = sr != NULL ? sr->hash : (strcmp(pr->passwd, "x") == 0 ? "!" : pr->passwd);
        const char *st = "P";
        if (cur_hash == NULL || cur_hash[0] == '\0') st = "NP";
        else if (cur_hash[0] == '!' || cur_hash[0] == '*') st = "L";
        (void)printf("%s %s\n", pr->name, st);
        au_sp_free(&sp);
        au_pw_free(&pw);
        return 0;
    }

    au_pw_free(&pw);
    if (opt_l || opt_u) {
        return passwd_lock_unlock(uname, opt_l);
    }
    return passwd_change_secret(uname, ruid);
}

/* ---------- shared env + shell exec helper ---------- */

#ifndef MICROS_HOST_TEST
static bool apply_session_env(
    const struct au_pw_rec *pr,
    bool reset_env,
    const char *shell
)
{
    static char *empty_env[1] = {NULL};
    static const char *const dangerous_vars[] = {
        "LD_LIBRARY_PATH", "LD_PRELOAD", "IFS", "ENV", "NLSPATH",
        "DATEMSK", "MICROS_SYSLOG_PATH", "MICROS_SYSLOG_SOCK", "MICROS_UTMPX_PATH",
    };
    char saved_term[64];
    const char *term = getenv("TERM");

    saved_term[0] = '\0';
    if (term != NULL && term[0] != '\0') {
        (void)snprintf(saved_term, sizeof(saved_term), "%s", term);
    }
    if (reset_env) {
        environ = empty_env;
        if (setenv("PATH", "/bin:/sbin:/usr/bin", 1) != 0
            || setenv("TERM", saved_term[0] != '\0' ? saved_term : "vt100", 1) != 0) {
            return false;
        }
    } else {
        for (size_t i = 0U; i < sizeof(dangerous_vars) / sizeof(dangerous_vars[0]); ++i) {
            if (unsetenv(dangerous_vars[i]) != 0) return false;
        }
        if (setenv("PATH", "/bin:/sbin:/usr/bin", 1) != 0) return false;
    }
    if (setenv("USER", pr->name, 1) != 0
        || setenv("LOGNAME", pr->name, 1) != 0
        || setenv("HOME", pr->dir[0] != '\0' ? pr->dir : "/", 1) != 0
        || setenv("SHELL", shell, 1) != 0) {
        return false;
    }
    return true;
}
#endif

/* ---------- su ---------- */

int au_cmd_su(int argc, char **argv)
{
    bool login_shell = false;
    const char *shell_override = NULL;
    const char *cmd = NULL;
    const char *target = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0 || strcmp(argv[i], "-l") == 0) {
            login_shell = true;
        } else if (strcmp(argv[i], "-s") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "su: -s requires shell path\n");
                return 1;
            }
            shell_override = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "su: -c requires command\n");
                return 1;
            }
            cmd = argv[++i];
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "su: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (target == NULL) {
            target = argv[i];
        } else {
            (void)fprintf(stderr, "usage: su [-|-l] [-s shell] [-c command] [user]\n");
            return 1;
        }
    }
    if (target == NULL) target = "root";

    uid_t ruid = au_real_uid();

    if (shell_override != NULL && ruid != 0U) {
        (void)fprintf(stderr, "su: only root may override shell with -s\n");
        return 1;
    }

    struct au_pw_tab pw = {0};

    if (!au_pw_load(&pw)) {
        (void)fprintf(stderr, "su: cannot read passwd database\n");
        return 1;
    }
    struct au_pw_rec *pr = au_pw_find_name(&pw, target);

    if (pr == NULL) {
        (void)fprintf(stderr, "su: unknown user '%s'\n", target);
        au_pw_free(&pw);
        return 1;
    }
    if (ruid != 0U) {
        char pass[AU_PASS_MAX];
        memset(pass, 0, sizeof(pass));
        int n = au_read_line(STDIN_FILENO, pass, sizeof(pass), true, "Password: ");
        bool ok = (n > 0) && au_verify_password(pr->name, pass);
        au_zero_mem(pass, sizeof(pass));
        if (!ok) {
            (void)fprintf(stderr, "su: authentication failure\n");
            au_pw_free(&pw);
            return 1;
        }
    }

    const char *shell = shell_override != NULL ? shell_override
        : (pr->shell[0] != '\0' ? pr->shell : "/bin/sh");

    if (!au_valid_abs_path(shell)) {
        (void)fprintf(stderr, "su: invalid shell path\n");
        au_pw_free(&pw);
        return 1;
    }
#ifdef MICROS_HOST_TEST
    (void)login_shell;
    (void)cmd;
    au_pw_free(&pw);
    return 0;
#else
    if (!au_drop_credentials((uid_t)pr->uid, (gid_t)pr->gid, pr->name)) {
        (void)fprintf(stderr, "su: failed dropping credentials\n");
        au_pw_free(&pw);
        return 1;
    }
    if (!apply_session_env(pr, login_shell, shell)) {
        (void)fprintf(stderr, "su: failed initializing environment\n");
        au_pw_free(&pw);
        return 1;
    }
    if (login_shell) {
        const char *home = pr->dir[0] != '\0' ? pr->dir : "/";
        if (chdir(home) != 0) {
            (void)chdir("/");
        }
    }
    char *sh_dup = strdup(shell);
    au_pw_free(&pw);
    if (sh_dup == NULL) return 1;

    if (cmd != NULL) {
        char *c_dup = strdup(cmd);
        if (c_dup == NULL) { free(sh_dup); return 1; }
        char *sh_argv[4] = {sh_dup, "-c", c_dup, NULL};
        (void)execv(sh_dup, sh_argv);
        free(c_dup);
    } else {
        char *sh_argv[2] = {sh_dup, NULL};
        (void)execv(sh_dup, sh_argv);
    }
    (void)fprintf(stderr, "su: cannot execute '%s': %s\n", sh_dup, strerror(errno));
    free(sh_dup);
    return 126;
#endif
}

/* ---------- login ---------- */

int au_cmd_login(int argc, char **argv)
{
    bool opt_f = false, opt_p = false;
    const char *user_arg = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-f") == 0) opt_f = true;
        else if (strcmp(argv[i], "-p") == 0) opt_p = true;
        else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            (void)fprintf(stderr, "login: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (user_arg == NULL) {
            user_arg = argv[i];
        } else {
            (void)fprintf(stderr, "usage: login [-f] [-p] [user]\n");
            return 1;
        }
    }
    if (au_real_uid() != 0U || au_eff_uid() != 0U) {
        (void)fprintf(stderr, "login: permission denied\n");
        return 1;
    }

    char user_buf[AU_NAME_MAX + 1];
    char pass_buf[AU_PASS_MAX];
    const char *uname = user_arg;
    int max_tries = (isatty(STDIN_FILENO) == 1 && !opt_f) ? 3 : 1;
    struct au_pw_tab pw = {0};
    struct au_pw_rec *pr = NULL;

    for (int attempt = 0; attempt < max_tries; ++attempt) {
        if (uname == NULL || attempt > 0) {
            if (au_read_line(STDIN_FILENO, user_buf, sizeof(user_buf), false, "login: ") <= 0) {
                return 1;
            }
            uname = user_buf;
        }
        bool auth_ok = false;
        if (opt_f) {
            auth_ok = au_valid_name(uname);
        } else {
            memset(pass_buf, 0, sizeof(pass_buf));
            int n = au_read_line(STDIN_FILENO, pass_buf, sizeof(pass_buf), true, "Password: ");
            auth_ok = (n > 0) && au_valid_name(uname) && au_verify_password(uname, pass_buf);
            au_zero_mem(pass_buf, sizeof(pass_buf));
        }
        if (auth_ok && au_pw_load(&pw)) {
            pr = au_pw_find_name(&pw, uname);
            if (pr != NULL) break;
            au_pw_free(&pw);
        }
        (void)fprintf(stderr, "Login incorrect\n");
        uname = NULL;
    }
    if (pr == NULL) {
        au_pw_free(&pw);
        return 1;
    }

    const char *shell = pr->shell[0] != '\0' ? pr->shell : "/bin/sh";
    if (!au_valid_abs_path(shell)) {
        (void)fprintf(stderr, "login: invalid shell path\n");
        au_pw_free(&pw);
        return 1;
    }
#ifdef MICROS_HOST_TEST
    (void)opt_p;
    au_pw_free(&pw);
    return 0;
#else
    if (!au_drop_credentials((uid_t)pr->uid, (gid_t)pr->gid, pr->name)) {
        (void)fprintf(stderr, "login: failed dropping credentials\n");
        au_pw_free(&pw);
        return 1;
    }
    if (!apply_session_env(pr, !opt_p, shell)) {
        (void)fprintf(stderr, "login: failed initializing environment\n");
        au_pw_free(&pw);
        return 1;
    }
    const char *home = pr->dir[0] != '\0' ? pr->dir : "/";
    if (chdir(home) != 0) {
        (void)chdir("/");
    }
    char *sh_dup = strdup(shell);
    au_pw_free(&pw);
    if (sh_dup == NULL) return 1;

    char *sh_argv[2] = {sh_dup, NULL};
    (void)execv(sh_dup, sh_argv);
    (void)fprintf(stderr, "login: cannot execute '%s': %s\n", sh_dup, strerror(errno));
    free(sh_dup);
    return 126;
#endif
}
