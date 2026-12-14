#include "user/posix_auth_utils/au_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

extern char **environ;

enum {
    SUDO_LINE_MAX = 512,
    SUDO_PATH_MAX = 256,
    SUDO_CMD_MAX = 64,
};

struct sudo_cmnd_spec {
    bool nopasswd;
    bool all_cmds;
    char *path;     /* NULL if all_cmds */
    bool has_args;  /* true if rule explicitly constrained arguments */
    char *args;     /* NULL if unconstrained; "" means no arguments permitted */
};

struct sudo_rule {
    bool is_group;
    char *principal;
    char *host;
    char *runas_user;   /* "ALL" or username */
    char *runas_group;  /* NULL, "ALL", or groupname */
    struct sudo_cmnd_spec *cmds;
    size_t cmd_count;
    size_t cmd_cap;
};

struct sudo_policy {
    bool env_reset;
    char secure_path[SUDO_PATH_MAX];
    struct sudo_rule *rules;
    size_t rule_count;
    size_t rule_cap;
};

static void sudo_policy_init(struct sudo_policy *pol)
{
    memset(pol, 0, sizeof(*pol));
    pol->env_reset = true;
    (void)snprintf(pol->secure_path, sizeof(pol->secure_path), "%s", "/sbin:/bin");
}

static void sudo_policy_free(struct sudo_policy *pol)
{
    for (size_t i = 0U; i < pol->rule_count; ++i) {
        free(pol->rules[i].principal);
        free(pol->rules[i].host);
        free(pol->rules[i].runas_user);
        free(pol->rules[i].runas_group);
        for (size_t j = 0U; j < pol->rules[i].cmd_count; ++j) {
            free(pol->rules[i].cmds[j].path);
            free(pol->rules[i].cmds[j].args);
        }
        free(pol->rules[i].cmds);
    }
    free(pol->rules);
    memset(pol, 0, sizeof(*pol));
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

static char *dup_slice(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1U);

    if (p == NULL) {
        return NULL;
    }
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static bool parse_defaults_line(struct sudo_policy *pol, const char *p)
{
    p = skip_ws(p);
    if (*p == '\0') {
        return false;
    }
    while (*p != '\0') {
        p = skip_ws(p);
        if (*p == '\0') {
            break;
        }
        if (strncmp(p, "env_reset", 9U) == 0 && (p[9] == '\0' || p[9] == ',' || p[9] == ' ' || p[9] == '\t')) {
            pol->env_reset = true;
            p += 9;
        } else if (strncmp(p, "!env_reset", 10U) == 0
                   && (p[10] == '\0' || p[10] == ',' || p[10] == ' ' || p[10] == '\t')) {
            pol->env_reset = false;
            p += 10;
        } else if (strncmp(p, "secure_path=", 12U) == 0) {
            p += 12;
            const char *start;
            size_t len;

            if (*p == '"') {
                ++p;
                start = p;
                while (*p != '\0' && *p != '"') {
                    ++p;
                }
                if (*p != '"') {
                    return false;
                }
                len = (size_t)(p - start);
                ++p;
            } else {
                start = p;
                while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') {
                    ++p;
                }
                len = (size_t)(p - start);
            }
            if (len == 0U || len >= sizeof(pol->secure_path)) {
                return false;
            }
            memcpy(pol->secure_path, start, len);
            pol->secure_path[len] = '\0';
        } else {
            /* Accept unknown simple Defaults tokens only if well-formed identifier[=val]. */
            const char *s = p;
            if (*p == '!') ++p;
            if (!isalpha((unsigned char)*p) && *p != '_') {
                return false;
            }
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            if (*p == '=') {
                ++p;
                if (*p == '"') {
                    ++p;
                    while (*p != '\0' && *p != '"') ++p;
                    if (*p != '"') return false;
                    ++p;
                } else {
                    while (*p != '\0' && *p != ',' && *p != ' ' && *p != '\t') ++p;
                }
            }
            (void)s;
        }
        p = skip_ws(p);
        if (*p == ',') {
            ++p;
        } else if (*p != '\0') {
            return false;
        }
    }
    return true;
}

static bool rule_add_cmnd(struct sudo_rule *r, const struct sudo_cmnd_spec *spec)
{
    if (r->cmd_count >= r->cmd_cap) {
        size_t nc = r->cmd_cap == 0U ? 4U : r->cmd_cap * 2U;
        struct sudo_cmnd_spec *arr = (struct sudo_cmnd_spec *)realloc(r->cmds, nc * sizeof(*arr));
        if (arr == NULL) {
            return false;
        }
        r->cmds = arr;
        r->cmd_cap = nc;
    }
    r->cmds[r->cmd_count++] = *spec;
    return true;
}

static bool parse_rule_line(struct sudo_policy *pol, const char *line)
{
    const char *p = skip_ws(line);
    struct sudo_rule r;

    memset(&r, 0, sizeof(r));
    if (*p == '%') {
        r.is_group = true;
        ++p;
    }
    const char *ps = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        ++p;
    }
    size_t plen = (size_t)(p - ps);
    if (plen == 0U || plen > AU_NAME_MAX) {
        return false;
    }
    r.principal = dup_slice(ps, plen);
    if (r.principal == NULL || !au_valid_name(r.principal)) {
        goto fail;
    }

    p = skip_ws(p);
    const char *hs = p;
    while (*p != '\0' && *p != '=' && *p != ' ' && *p != '\t') {
        ++p;
    }
    size_t hlen = (size_t)(p - hs);
    if (hlen == 0U) {
        goto fail;
    }
    r.host = dup_slice(hs, hlen);
    if (r.host == NULL) {
        goto fail;
    }
    p = skip_ws(p);
    if (*p != '=') {
        goto fail;
    }
    ++p;
    p = skip_ws(p);

    if (*p == '(') {
        ++p;
        p = skip_ws(p);
        const char *us = p;
        while (*p != '\0' && *p != ':' && *p != ')' && *p != ' ' && *p != '\t') {
            ++p;
        }
        size_t ulen = (size_t)(p - us);
        if (ulen == 0U) {
            goto fail;
        }
        r.runas_user = dup_slice(us, ulen);
        if (r.runas_user == NULL) {
            goto fail;
        }
        p = skip_ws(p);
        if (*p == ':') {
            ++p;
            p = skip_ws(p);
            const char *gs = p;
            while (*p != '\0' && *p != ')' && *p != ' ' && *p != '\t') {
                ++p;
            }
            size_t glen = (size_t)(p - gs);
            if (glen > 0U) {
                r.runas_group = dup_slice(gs, glen);
                if (r.runas_group == NULL) {
                    goto fail;
                }
            }
            p = skip_ws(p);
        }
        if (*p != ')') {
            goto fail;
        }
        ++p;
    } else {
        r.runas_user = strdup("root");
        if (r.runas_user == NULL) {
            goto fail;
        }
    }

    bool cur_nopasswd = false;
    for (;;) {
        p = skip_ws(p);
        if (*p == '\0') {
            break;
        }
        if (strncmp(p, "NOPASSWD:", 9U) == 0) {
            cur_nopasswd = true;
            p = skip_ws(p + 9);
        } else if (strncmp(p, "PASSWD:", 7U) == 0) {
            cur_nopasswd = false;
            p = skip_ws(p + 7);
        }
        if (*p == '\0') {
            goto fail;
        }
        const char *item_start = p;
        while (*p != '\0' && *p != ',') {
            ++p;
        }
        const char *item_end = p;
        while (item_end > item_start && (item_end[-1] == ' ' || item_end[-1] == '\t')) {
            --item_end;
        }
        size_t ilen = (size_t)(item_end - item_start);
        if (ilen == 0U) {
            goto fail;
        }
        struct sudo_cmnd_spec cs;
        memset(&cs, 0, sizeof(cs));
        cs.nopasswd = cur_nopasswd;
        if (ilen == 3U && memcmp(item_start, "ALL", 3U) == 0) {
            cs.all_cmds = true;
        } else {
            const char *sp = item_start;
            while (sp < item_end && *sp != ' ' && *sp != '\t') {
                ++sp;
            }
            size_t cmd_len = (size_t)(sp - item_start);
            if (cmd_len < 2U || item_start[0] != '/') {
                goto fail;
            }
            cs.path = dup_slice(item_start, cmd_len);
            if (cs.path == NULL) {
                goto fail;
            }
            while (sp < item_end && (*sp == ' ' || *sp == '\t')) {
                ++sp;
            }
            if (sp < item_end) {
                cs.has_args = true;
                size_t alen = (size_t)(item_end - sp);
                if (alen == 2U && sp[0] == '"' && sp[1] == '"') {
                    cs.args = strdup("");
                } else {
                    cs.args = dup_slice(sp, alen);
                }
                if (cs.args == NULL) {
                    free(cs.path);
                    goto fail;
                }
            }
        }
        if (!rule_add_cmnd(&r, &cs)) {
            free(cs.path);
            free(cs.args);
            goto fail;
        }
        if (*p == ',') {
            ++p;
            if (*skip_ws(p) == '\0') {
                goto fail;
            }
        }
    }
    if (r.cmd_count == 0U) {
        goto fail;
    }
    if (pol->rule_count >= pol->rule_cap) {
        size_t nc = pol->rule_cap == 0U ? 8U : pol->rule_cap * 2U;
        struct sudo_rule *nr = (struct sudo_rule *)realloc(pol->rules, nc * sizeof(*nr));
        if (nr == NULL) {
            goto fail;
        }
        pol->rules = nr;
        pol->rule_cap = nc;
    }
    pol->rules[pol->rule_count++] = r;
    return true;

fail:
    free(r.principal);
    free(r.host);
    free(r.runas_user);
    free(r.runas_group);
    for (size_t j = 0U; j < r.cmd_count; ++j) {
        free(r.cmds[j].path);
        free(r.cmds[j].args);
    }
    free(r.cmds);
    return false;
}

static bool sudo_policy_load_secure(
    const char *path,
    bool require_root_owner,
    struct sudo_policy *pol,
    size_t *bad_line_out,
    char *err,
    size_t err_cap
)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    FILE *f;
    char *line;
    size_t lineno = 0U;

    sudo_policy_init(pol);
    if (fd < 0) {
        (void)snprintf(err, err_cap, "cannot open %s: %s", path, strerror(errno));
        return false;
    }
    if (fstat(fd, &st) != 0) {
        int saved = errno;
        (void)close(fd);
        (void)snprintf(err, err_cap, "cannot stat %s: %s", path, strerror(saved));
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        (void)close(fd);
        (void)snprintf(err, err_cap, "%s is not a regular file", path);
        return false;
    }
    if (require_root_owner && st.st_uid != 0U) {
        (void)close(fd);
        (void)snprintf(err, err_cap, "%s is owned by uid %u, should be 0", path, (unsigned)st.st_uid);
        return false;
    }
    if ((st.st_mode & 0027U) != 0U) {
        (void)close(fd);
        (void)snprintf(err, err_cap, "%s has insecure mode %04o (must not allow group-write or world access)",
                       path, (unsigned)(st.st_mode & 07777U));
        return false;
    }
    f = fdopen(fd, "r");
    if (f == NULL) {
        int saved = errno;
        (void)close(fd);
        (void)snprintf(err, err_cap, "cannot open %s: %s", path, strerror(saved));
        return false;
    }
    line = (char *)malloc(SUDO_LINE_MAX);
    if (line == NULL) {
        fclose(f);
        (void)snprintf(err, err_cap, "out of memory");
        return false;
    }
    while (fgets(line, SUDO_LINE_MAX, f) != NULL) {
        ++lineno;
        size_t len = strlen(line);
        if (len > 0U && line[len - 1U] != '\n' && !feof(f)) {
            free(line);
            fclose(f);
            sudo_policy_free(pol);
            if (bad_line_out != NULL) *bad_line_out = lineno;
            (void)snprintf(err, err_cap, "line %zu exceeds maximum length", lineno);
            return false;
        }
        while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r')) {
            line[--len] = '\0';
        }
        /* Strip comments (respecting double quotes). */
        bool in_q = false;
        for (size_t i = 0U; i < len; ++i) {
            if (line[i] == '"') in_q = !in_q;
            else if (line[i] == '#' && !in_q) {
                line[i] = '\0';
                break;
            }
        }
        const char *p = skip_ws(line);
        if (*p == '\0') {
            continue;
        }
        bool ok;
        if (strncmp(p, "Defaults", 8U) == 0 && (p[8] == ' ' || p[8] == '\t')) {
            ok = parse_defaults_line(pol, p + 8);
        } else {
            ok = parse_rule_line(pol, p);
        }
        if (!ok) {
            free(line);
            fclose(f);
            sudo_policy_free(pol);
            if (bad_line_out != NULL) *bad_line_out = lineno;
            (void)snprintf(err, err_cap, "syntax error in %s near line %zu", path, lineno);
            return false;
        }
    }
    free(line);
    fclose(f);
    return true;
}

static bool sudo_user_in_group(
    const struct au_pw_rec *caller,
    struct au_gr_tab *gr_tab,
    const char *group_name
)
{
    struct au_gr_rec *gr = au_gr_find_name(gr_tab, group_name);

    if (gr == NULL) {
        return false;
    }
    if (caller->gid == gr->gid) {
        return true;
    }
    return au_gr_has_member(gr, caller->name);
}

static bool sudo_rule_matches_caller(
    const struct sudo_rule *r,
    const struct au_pw_rec *caller,
    struct au_gr_tab *gr_tab,
    const char *hostname
)
{
    if (strcmp(r->host, "ALL") != 0 && strcmp(r->host, hostname) != 0) {
        return false;
    }
    if (!r->is_group) {
        return strcmp(r->principal, caller->name) == 0;
    }
    return sudo_user_in_group(caller, gr_tab, r->principal);
}

static bool sudo_rule_matches_runas(
    const struct sudo_rule *r,
    const char *target_user,
    const char *target_group
)
{
    if (strcmp(r->runas_user, "ALL") != 0 && strcmp(r->runas_user, target_user) != 0) {
        return false;
    }
    if (target_group != NULL) {
        if (r->runas_group == NULL) {
            return false;
        }
        if (strcmp(r->runas_group, "ALL") != 0 && strcmp(r->runas_group, target_group) != 0) {
            return false;
        }
    }
    return true;
}

static bool sudo_args_match(const char *pattern, const char *joined_args)
{
    if (strcmp(pattern, "*") == 0) {
        return true;
    }
    size_t plen = strlen(pattern);
    if (plen > 0U && pattern[plen - 1U] == '*') {
        return strncmp(joined_args, pattern, plen - 1U) == 0;
    }
    return strcmp(joined_args, pattern) == 0;
}

static bool sudo_evaluate_policy(
    const struct sudo_policy *pol,
    const struct au_pw_rec *caller,
    struct au_gr_tab *gr_tab,
    const char *hostname,
    const char *target_user,
    const char *target_group,
    const char *cmd_path,
    const char *joined_args,
    bool *nopasswd_out,
    bool *all_cmds_out
)
{
    bool allowed = false;
    bool nopw = false;
    bool matched_all = false;

    for (size_t i = 0U; i < pol->rule_count; ++i) {
        const struct sudo_rule *r = &pol->rules[i];

        if (!sudo_rule_matches_caller(r, caller, gr_tab, hostname)
            || !sudo_rule_matches_runas(r, target_user, target_group)) {
            continue;
        }
        for (size_t j = 0U; j < r->cmd_count; ++j) {
            const struct sudo_cmnd_spec *cs = &r->cmds[j];

            if (cs->all_cmds) {
                allowed = true;
                nopw = cs->nopasswd;
                matched_all = true;
            } else if (strcmp(cs->path, cmd_path) == 0) {
                if (!cs->has_args || sudo_args_match(cs->args, joined_args)) {
                    allowed = true;
                    nopw = cs->nopasswd;
                    matched_all = false;
                }
            }
        }
    }
    if (allowed) {
        if (nopasswd_out != NULL) {
            *nopasswd_out = nopw;
        }
        if (all_cmds_out != NULL) {
            *all_cmds_out = matched_all;
        }
    }
    return allowed;
}

static bool sudo_resolve_command(
    const char *cmd,
    const char *search_path,
    char *resolved,
    size_t cap
)
{
    struct stat st;

    if (cmd == NULL || cmd[0] == '\0') {
        return false;
    }
    if (strchr(cmd, '/') != NULL) {
        size_t clen = strlen(cmd);

        if (clen >= cap) {
            return false;
        }
        if (stat(cmd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111U) != 0U) {
            memcpy(resolved, cmd, clen + 1U);
            return true;
        }
        return false;
    }
    const char *p = (search_path != NULL && search_path[0] != '\0') ? search_path : "/sbin:/bin";
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon != NULL ? (size_t)(colon - p) : strlen(p);

        if (dlen > 0U && dlen + 1U + strlen(cmd) < cap) {
            memcpy(resolved, p, dlen);
            resolved[dlen] = '/';
            (void)snprintf(resolved + dlen + 1U, cap - dlen - 1U, "%s", cmd);
            if (stat(resolved, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111U) != 0U) {
                return true;
            }
        }
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    return false;
}

static void sudo_audit_log(int prio, const char *caller, const char *target, const char *detail)
{
    openlog("sudo", LOG_PID, LOG_AUTH);
    syslog(prio, "%s : USER=%s ; %s", caller != NULL ? caller : "unknown",
           target != NULL ? target : "root", detail != NULL ? detail : "");
    closelog();
}

static void sudo_print_list(
    const struct sudo_policy *pol,
    const struct au_pw_rec *caller,
    struct au_gr_tab *gr_tab,
    const char *hostname
)
{
    printf("User %s may run the following commands on %s:\n", caller->name, hostname);
    for (size_t i = 0U; i < pol->rule_count; ++i) {
        const struct sudo_rule *r = &pol->rules[i];

        if (!sudo_rule_matches_caller(r, caller, gr_tab, hostname)) {
            continue;
        }
        printf("    (%s%s%s) ",
               r->runas_user,
               r->runas_group != NULL ? ":" : "",
               r->runas_group != NULL ? r->runas_group : "");
        for (size_t j = 0U; j < r->cmd_count; ++j) {
            const struct sudo_cmnd_spec *cs = &r->cmds[j];
            if (j > 0U) printf(", ");
            if (cs->nopasswd) printf("NOPASSWD: ");
            if (cs->all_cmds) {
                printf("ALL");
            } else {
                printf("%s", cs->path);
                if (cs->has_args) {
                    printf(" %s", cs->args[0] != '\0' ? cs->args : "\"\"");
                }
            }
        }
        printf("\n");
    }
}

#ifndef MICROS_HOST_TEST
static bool sudo_prepare_env(
    const struct sudo_policy *pol,
    const struct au_pw_rec *caller,
    const struct au_pw_rec *target,
    const char *cmd_str,
    bool preserve_env,
    bool set_home
)
{
    static char *empty_env[1] = {NULL};
    static const char *const strip_vars[] = {
        "LD_LIBRARY_PATH", "LD_PRELOAD", "LD_DEBUG", "IFS", "ENV", "BASH_ENV",
        "CDPATH", "NLSPATH", "DATEMSK", "SHELLOPTS", "MICROS_CRT0",
        "MICROS_SYSLOG_PATH", "MICROS_SYSLOG_SOCK", "MICROS_UTMPX_PATH",
    };
    char saved_term[64];
    char num_buf[32];
    const char *term = getenv("TERM");

    saved_term[0] = '\0';
    if (term != NULL && term[0] != '\0') {
        (void)snprintf(saved_term, sizeof(saved_term), "%s", term);
    }
    if (pol->env_reset && !preserve_env) {
        environ = empty_env;
        if (setenv("PATH", pol->secure_path, 1) != 0
            || setenv("TERM", saved_term[0] != '\0' ? saved_term : "vt100", 1) != 0) {
            return false;
        }
    } else {
        /* Strip every LD_* variable dynamically in addition to known dangerous vars. */
        for (bool found = true; found && environ != NULL; ) {
            found = false;
            for (size_t i = 0U; environ[i] != NULL; ++i) {
                if (strncmp(environ[i], "LD_", 3U) == 0) {
                    const char *eq = strchr(environ[i], '=');

                    if (eq == NULL) {
                        return false;
                    }
                    size_t nlen = (size_t)(eq - environ[i]);
                    char *name = dup_slice(environ[i], nlen);

                    if (name == NULL || unsetenv(name) != 0) {
                        free(name);
                        return false;
                    }
                    free(name);
                    found = true;
                    break;
                }
            }
        }
        for (size_t i = 0U; i < sizeof(strip_vars) / sizeof(strip_vars[0]); ++i) {
            if (unsetenv(strip_vars[i]) != 0) {
                return false;
            }
        }
        if (setenv("PATH", pol->secure_path, 1) != 0) {
            return false;
        }
    }
    if (setenv("USER", target->name, 1) != 0
        || setenv("LOGNAME", target->name, 1) != 0
        || setenv("SHELL", target->shell[0] != '\0' ? target->shell : "/bin/sh", 1) != 0
        || setenv("SUDO_USER", caller->name, 1) != 0
        || setenv("SUDO_COMMAND", cmd_str, 1) != 0) {
        return false;
    }
    if (set_home || pol->env_reset) {
        if (setenv("HOME", target->dir[0] != '\0' ? target->dir : "/", 1) != 0) {
            return false;
        }
    }
    (void)snprintf(num_buf, sizeof(num_buf), "%u", caller->uid);
    if (setenv("SUDO_UID", num_buf, 1) != 0) return false;
    (void)snprintf(num_buf, sizeof(num_buf), "%u", caller->gid);
    if (setenv("SUDO_GID", num_buf, 1) != 0) return false;
    return true;
}
#endif

static int sudo_authenticate_caller(const struct au_pw_rec *caller, bool non_interactive)
{
    if (caller->uid == 0U) {
        return 0;
    }
    if (non_interactive) {
        (void)fprintf(stderr, "sudo: a password is required\n");
        return 1;
    }
    char prompt[96];
    char pw[AU_PASS_MAX];

    (void)snprintf(prompt, sizeof(prompt), "[sudo] password for %s: ", caller->name);
    for (int attempt = 0; attempt < 3; ++attempt) {
        memset(pw, 0, sizeof(pw));
        if (au_read_line(STDIN_FILENO, pw, sizeof(pw), true, prompt) < 0) {
            au_zero_mem(pw, sizeof(pw));
            (void)fprintf(stderr, "sudo: no password was provided\n");
            return 1;
        }
        bool ok = au_verify_password(caller->name, pw);
        au_zero_mem(pw, sizeof(pw));
        if (ok) {
            return 0;
        }
        (void)fprintf(stderr, "Sorry, try again.\n");
    }
    (void)fprintf(stderr, "sudo: 3 incorrect password attempts\n");
    return 1;
}

int au_cmd_sudo(int argc, char **argv)
{
    bool opt_n = false;
    bool opt_l = false;
    bool opt_v = false;
    bool opt_s = false;
    bool opt_i = false;
    bool opt_E = false;
    bool opt_H = false;
    const char *target_user = "root";
    const char *target_group = NULL;
    int cmd_idx = argc;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) { cmd_idx = i + 1; break; }
        if (a[0] != '-' || a[1] == '\0') { cmd_idx = i; break; }
        if (strcmp(a, "-n") == 0) { opt_n = true; }
        else if (strcmp(a, "-k") == 0) { /* stateless: no cached ticket to invalidate */ }
        else if (strcmp(a, "-l") == 0) { opt_l = true; }
        else if (strcmp(a, "-v") == 0) { opt_v = true; }
        else if (strcmp(a, "-s") == 0) { opt_s = true; }
        else if (strcmp(a, "-i") == 0) { opt_i = true; opt_H = true; }
        else if (strcmp(a, "-E") == 0) { opt_E = true; }
        else if (strcmp(a, "-H") == 0) { opt_H = true; }
        else if (strcmp(a, "-u") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "sudo: -u requires user\n"); return 1; }
            target_user = argv[++i];
        } else if (strcmp(a, "-g") == 0) {
            if (i + 1 >= argc) { (void)fprintf(stderr, "sudo: -g requires group\n"); return 1; }
            target_group = argv[++i];
        } else {
            (void)fprintf(stderr, "usage: sudo [-nklvsiEH] [-u user] [-g group] [--] [command [args...]]\n");
            return 1;
        }
    }

    uid_t ruid = au_real_uid();
    uid_t euid = au_eff_uid();

    if (euid != 0U) {
        (void)fprintf(
            stderr,
            "sudo: effective uid is not 0, is /bin/sudo setuid root (or blocked by nosuid/no_new_privs)?\n"
        );
        return 1;
    }

    struct sudo_policy *pol = (struct sudo_policy *)calloc(1U, sizeof(*pol));
    char *err = (char *)malloc(256U);
    char *resolved = (char *)malloc(SUDO_PATH_MAX);
    char *joined_args = (char *)malloc(SUDO_LINE_MAX);
    if (pol == NULL || err == NULL || resolved == NULL || joined_args == NULL) {
        free(pol); free(err); free(resolved); free(joined_args);
        (void)fprintf(stderr, "sudo: out of memory\n");
        return 1;
    }
    err[0] = '\0';
    resolved[0] = '\0';
    joined_args[0] = '\0';
    sudo_policy_init(pol);
    struct au_pw_tab pw = {0};
    struct au_gr_tab gr = {0};
    int rc = 1;

    const char *spath = au_sudoers_path();
    bool req_root = (strcmp(spath, "/etc/sudoers") == 0);
    if (!sudo_policy_load_secure(spath, req_root, pol, NULL, err, 256U)) {
        (void)fprintf(stderr, "sudo: %s\n", err);
        goto done;
    }
    if (!au_pw_load(&pw) || !au_gr_load(&gr)) {
        (void)fprintf(stderr, "sudo: cannot read account databases\n");
        goto done;
    }

    struct au_pw_rec *caller = au_pw_find_uid(&pw, (uint32_t)ruid);
    if (caller == NULL) {
        (void)fprintf(stderr, "sudo: unknown caller uid %u\n", (unsigned)ruid);
        goto done;
    }

    char hostname[64];
    memset(hostname, 0, sizeof(hostname));
    if (gethostname(hostname, sizeof(hostname) - 1U) != 0 || hostname[0] == '\0') {
        (void)snprintf(hostname, sizeof(hostname), "micros");
    }

    if (opt_l) {
        bool any_rule = false;
        bool all_nopw = true;
        for (size_t i = 0U; i < pol->rule_count; ++i) {
            if (sudo_rule_matches_caller(&pol->rules[i], caller, &gr, hostname)) {
                any_rule = true;
                for (size_t j = 0U; j < pol->rules[i].cmd_count; ++j) {
                    if (!pol->rules[i].cmds[j].nopasswd) all_nopw = false;
                }
            }
        }
        if (!any_rule) {
            (void)fprintf(stderr, "Sorry, user %s may not run sudo on %s.\n", caller->name, hostname);
            goto done;
        }
        if (!all_nopw && sudo_authenticate_caller(caller, opt_n) != 0) {
            sudo_audit_log(LOG_AUTH | LOG_WARNING, caller->name, target_user, "auth failure (-l)");
            goto done;
        }
        sudo_print_list(pol, caller, &gr, hostname);
        rc = 0;
        goto done;
    }

    if (opt_v) {
        bool any_rule = false;
        for (size_t i = 0U; i < pol->rule_count; ++i) {
            if (sudo_rule_matches_caller(&pol->rules[i], caller, &gr, hostname)) {
                any_rule = true;
                break;
            }
        }
        if (!any_rule) {
            (void)fprintf(stderr, "Sorry, user %s may not run sudo on %s.\n", caller->name, hostname);
            goto done;
        }
        rc = sudo_authenticate_caller(caller, opt_n);
        goto done;
    }

    struct au_pw_rec *target = au_pw_find_name(&pw, target_user);
    if (target == NULL) {
        (void)fprintf(stderr, "sudo: unknown user: %s\n", target_user);
        goto done;
    }
    gid_t target_gid = (gid_t)target->gid;
    if (target_group != NULL) {
        struct au_gr_rec *tgr = au_gr_find_name(&gr, target_group);
        if (tgr == NULL) {
            (void)fprintf(stderr, "sudo: unknown group: %s\n", target_group);
            goto done;
        }
        target_gid = (gid_t)tgr->gid;
    }

    const char *raw_cmd = NULL;
    if (opt_s || opt_i) {
        raw_cmd = target->shell[0] != '\0' ? target->shell : "/bin/sh";
    } else if (cmd_idx < argc) {
        raw_cmd = argv[cmd_idx];
    } else {
        (void)fprintf(stderr, "usage: sudo [-nklvsiEH] [-u user] [-g group] [--] <command> [args...]\n");
        goto done;
    }

    if (!sudo_resolve_command(raw_cmd, pol->secure_path, resolved, SUDO_PATH_MAX)) {
        (void)fprintf(stderr, "sudo: %s: command not found\n", raw_cmd);
        goto done;
    }

    /* Join command arguments for rule matching and audit logging; fail closed on overflow. */
    size_t jpos = 0U;
    int first_arg = (opt_s || opt_i) ? cmd_idx : (cmd_idx + 1);
    if (!opt_s && !opt_i && (size_t)(argc - first_arg) >= (size_t)(SUDO_CMD_MAX - 1)) {
        (void)fprintf(stderr, "sudo: too many command arguments\n");
        goto done;
    }
    if ((opt_s || opt_i) && cmd_idx < argc) {
        memcpy(joined_args, "-c", 3U);
        jpos = 2U;
    }
    for (int i = first_arg; i < argc; ++i) {
        size_t al = strlen(argv[i]);
        if (jpos + (jpos > 0U ? 1U : 0U) + al >= SUDO_LINE_MAX) {
            (void)fprintf(stderr, "sudo: command arguments too long\n");
            goto done;
        }
        if (jpos > 0U) joined_args[jpos++] = ' ';
        memcpy(joined_args + jpos, argv[i], al);
        jpos += al;
        joined_args[jpos] = '\0';
    }

    bool nopasswd = false;
    bool matched_all_cmds = false;
    bool permitted = sudo_evaluate_policy(
        pol, caller, &gr, hostname, target->name, target_group, resolved, joined_args,
        &nopasswd, &matched_all_cmds
    );
    if (!permitted) {
        (void)fprintf(
            stderr, "Sorry, user %s is not allowed to execute '%s%s%s' as %s on %s.\n",
            caller->name, resolved, joined_args[0] != '\0' ? " " : "", joined_args,
            target->name, hostname
        );
        sudo_audit_log(LOG_AUTH | LOG_WARNING, caller->name, target->name, "command not allowed");
        goto done;
    }
    if (opt_E && ruid != 0U && !matched_all_cmds) {
        (void)fprintf(stderr, "sudo: sorry, you are not allowed to preserve the environment\n");
        sudo_audit_log(LOG_AUTH | LOG_WARNING, caller->name, target->name, "preserve environment denied");
        goto done;
    }

    if (!nopasswd && sudo_authenticate_caller(caller, opt_n) != 0) {
        sudo_audit_log(LOG_AUTH | LOG_WARNING, caller->name, target->name, "authentication failure");
        goto done;
    }

    {
        char *audit_buf = (char *)malloc(320U);
        if (audit_buf != NULL) {
            (void)snprintf(audit_buf, 320U, "COMMAND=%s%s%s",
                           resolved, joined_args[0] != '\0' ? " " : "", joined_args);
            sudo_audit_log(LOG_AUTH | LOG_NOTICE, caller->name, target->name, audit_buf);
            free(audit_buf);
        }
    }

#ifdef MICROS_HOST_TEST
    (void)opt_E; (void)opt_H; (void)target_gid;
    rc = 0;
#else
    if (!sudo_prepare_env(pol, caller, target, resolved, opt_E, opt_H)) {
        (void)fprintf(stderr, "sudo: failed preparing environment\n");
        goto done;
    }
    if (!au_drop_credentials((uid_t)target->uid, target_gid, target->name)) {
        (void)fprintf(stderr, "sudo: failed switching credentials\n");
        goto done;
    }
    if (opt_i && target->dir[0] != '\0') {
        (void)chdir(target->dir);
    }

    char **exec_argv = (char **)calloc(SUDO_CMD_MAX, sizeof(char *));
    if (exec_argv == NULL) {
        goto done;
    }
    size_t ea = 0U;
    exec_argv[ea++] = resolved;
    if ((opt_s || opt_i) && cmd_idx < argc) {
        exec_argv[ea++] = "-c";
        exec_argv[ea++] = joined_args + 3U; /* skip leading "-c " */
    } else if (!opt_s && !opt_i) {
        for (int i = cmd_idx + 1; i < argc && ea + 1U < SUDO_CMD_MAX; ++i) {
            exec_argv[ea++] = argv[i];
        }
    }
    exec_argv[ea] = NULL;
    execv(resolved, exec_argv);
    free(exec_argv);
    (void)fprintf(stderr, "sudo: unable to execute %s: %s\n", resolved, strerror(errno));
    rc = 126;
#endif

done:
    au_gr_free(&gr);
    au_pw_free(&pw);
    sudo_policy_free(pol);
    free(pol);
    free(err);
    free(resolved);
    free(joined_args);
    return rc;
}

int au_cmd_visudo(int argc, char **argv)
{
    bool check_only = false;
    bool quiet = false;
    const char *file = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-c") == 0) { check_only = true; }
        else if (strcmp(argv[i], "-q") == 0) { quiet = true; }
        else if (strcmp(argv[i], "-f") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "visudo: -f requires path\n");
                return 1;
            }
            file = argv[++i];
        } else {
            (void)fprintf(stderr, "usage: visudo [-c] [-q] [-f sudoers]\n");
            return 1;
        }
    }

    const char *target = file != NULL ? file : au_sudoers_path();
    bool is_default = (file == NULL);
    uid_t ruid = au_real_uid();

    if (!check_only && ruid != 0U) {
        (void)fprintf(stderr, "visudo: only root may edit %s\n", target);
        return 1;
    }
    if (check_only && is_default && ruid != 0U) {
        (void)fprintf(stderr, "visudo: permission denied reading %s\n", target);
        return 1;
    }
#ifndef MICROS_HOST_TEST
    /* Drop setuid root privileges before reading any non-default user-supplied -f path! */
    if (!is_default && ruid != 0U) {
        if (setgid(getgid()) != 0 || setuid(ruid) != 0) {
            (void)fprintf(stderr, "visudo: cannot drop privileges\n");
            return 1;
        }
    }
#endif

    char *err = (char *)malloc(256U);
    struct sudo_policy *pol = (struct sudo_policy *)calloc(1U, sizeof(*pol));
    size_t bad_line = 0U;

    if (err == NULL || pol == NULL) {
        free(err); free(pol);
        return 1;
    }
    err[0] = '\0';
    sudo_policy_init(pol);
    if (!sudo_policy_load_secure(
            target, is_default && strcmp(target, "/etc/sudoers") == 0,
            pol, &bad_line, err, 256U
        )) {
        if (!quiet) {
            (void)fprintf(stderr, "visudo: %s\n", err);
        }
        sudo_policy_free(pol);
        free(pol);
        free(err);
        return 1;
    }
    sudo_policy_free(pol);
    if (check_only) {
        if (!quiet) {
            printf("%s: parsed OK\n", target);
        }
        free(pol);
        free(err);
        return 0;
    }

#ifdef MICROS_HOST_TEST
    free(pol);
    free(err);
    return 0;
#else
    if (strlen(target) + 5U > SUDO_PATH_MAX) {
        (void)fprintf(stderr, "visudo: path too long\n");
        free(pol); free(err);
        return 1;
    }
    char *tmp_path = (char *)malloc(SUDO_PATH_MAX);
    char *io_buf = (char *)malloc(256U);
    if (tmp_path == NULL || io_buf == NULL) {
        free(tmp_path); free(io_buf); free(pol); free(err);
        return 1;
    }
    (void)snprintf(tmp_path, SUDO_PATH_MAX, "%s.tmp", target);
    int src_fd = open(target, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    int dst_fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (src_fd < 0 || dst_fd < 0) {
        if (src_fd >= 0) (void)close(src_fd);
        if (dst_fd >= 0) { (void)close(dst_fd); (void)unlink(tmp_path); }
        (void)fprintf(stderr, "visudo: cannot create temporary copy\n");
        free(tmp_path); free(io_buf); free(pol); free(err);
        return 1;
    }
    if (fchown(dst_fd, 0, 0) != 0) {
        (void)close(src_fd); (void)close(dst_fd); (void)unlink(tmp_path);
        (void)fprintf(stderr, "visudo: cannot set ownership on temporary copy\n");
        free(tmp_path); free(io_buf); free(pol); free(err);
        return 1;
    }
    FILE *src = fdopen(src_fd, "rb");
    FILE *dst = fdopen(dst_fd, "wb");
    if (src == NULL || dst == NULL) {
        if (src != NULL) fclose(src); else (void)close(src_fd);
        if (dst != NULL) fclose(dst); else (void)close(dst_fd);
        (void)unlink(tmp_path);
        (void)fprintf(stderr, "visudo: cannot create temporary copy\n");
        free(tmp_path); free(io_buf); free(pol); free(err);
        return 1;
    }
    size_t nr;
    while ((nr = fread(io_buf, 1U, 256U, src)) > 0U) {
        if (fwrite(io_buf, 1U, nr, dst) != nr) {
            fclose(src); fclose(dst); (void)unlink(tmp_path);
            free(tmp_path); free(io_buf); free(pol); free(err);
            return 1;
        }
    }
    fclose(src);
    if (fflush(dst) != 0 || fsync(fileno(dst)) != 0) {
        fclose(dst); (void)unlink(tmp_path);
        free(tmp_path); free(io_buf); free(pol); free(err);
        return 1;
    }
    fclose(dst);
    free(io_buf);

    const char *ed = getenv("VISUAL");
    if (ed == NULL || ed[0] == '\0') ed = getenv("EDITOR");
    if (ed == NULL || ed[0] == '\0') ed = "/bin/vi";

    pid_t pid = fork();
    if (pid == 0) {
        char *eav[] = {(char *)ed, tmp_path, NULL};
        execvp(ed, eav);
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        (void)unlink(tmp_path);
        (void)fprintf(stderr, "visudo: editor failed; %s unchanged\n", target);
        free(tmp_path); free(pol); free(err);
        return 1;
    }
    if (!sudo_policy_load_secure(tmp_path, true, pol, &bad_line, err, 256U)) {
        (void)unlink(tmp_path);
        (void)fprintf(stderr, "visudo: %s; %s unchanged\n", err, target);
        free(tmp_path); free(pol); free(err);
        return 1;
    }
    sudo_policy_free(pol);
    int vrc = 0;
    int vfd = open(tmp_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (vfd < 0 || fchown(vfd, 0, 0) != 0 || fchmod(vfd, 0440) != 0 || fsync(vfd) != 0) {
        if (vfd >= 0) (void)close(vfd);
        (void)unlink(tmp_path);
        (void)fprintf(stderr, "visudo: cannot finalize %s\n", target);
        vrc = 1;
    } else {
        (void)close(vfd);
        if (rename(tmp_path, target) != 0) {
            (void)unlink(tmp_path);
            (void)fprintf(stderr, "visudo: cannot install %s\n", target);
            vrc = 1;
        }
    }
    free(tmp_path);
    free(pol);
    free(err);
    return vrc;
#endif
}
