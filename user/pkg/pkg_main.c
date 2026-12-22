#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "lib/pkg/pkg_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct http_fetch_opts {
    const char *cacert_path;
    bool insecure;
};

static bool is_system_path(const char *p, const char *sys_root)
{
    size_t slen = strlen(sys_root);
    return strcmp(p, sys_root) == 0
        || (strncmp(p, sys_root, slen) == 0 && p[slen] == '/');
}

static void refresh_root_enforcement(struct pkg_config *cfg, bool check_pkgin)
{
    cfg->enforce_root = is_system_path(cfg->db_dir, "/var/db/pkg")
        || is_system_path(cfg->prefix, "/usr/pkg")
        || (check_pkgin && is_system_path(cfg->pkgin_dir, "/var/db/pkgin"));
}

static bool set_cfg_abs_path(
    char dst[PKG_PATH_MAX],
    const char *raw,
    const char *prog,
    const char *label
)
{
    if (!pkg_parse_abs_prefix(raw, dst, PKG_PATH_MAX)) {
        (void)fprintf(stderr, "%s: invalid %s path '%s'\n", prog, label, raw != NULL ? raw : "");
        return false;
    }
    return true;
}

static bool init_cfg_from_env(struct pkg_config *cfg, const char *prog, bool check_pkgin)
{
    const char *env_db = getenv("PKG_DBDIR");

    pkg_config_init_default(cfg);
    if (env_db != NULL && env_db[0] != '\0') {
        if (!set_cfg_abs_path(cfg->db_dir, env_db, prog, "PKG_DBDIR")) {
            return false;
        }
    }
    refresh_root_enforcement(cfg, check_pkgin);
    return true;
}

static const char *base_progname(const char *argv0)
{
    const char *sl;

    if (argv0 == NULL || argv0[0] == '\0') {
        return "pkg";
    }
    sl = strrchr(argv0, '/');
    return sl != NULL ? (sl + 1) : argv0;
}

static int pkg_http_fetch(const char *url, const char *dest_path, void *ctx)
{
    const struct http_fetch_opts *opts = (const struct http_fetch_opts *)ctx;

    if (strncmp(url, "file://", 7U) == 0) {
        return pkg_copy_file_mode(url + 7U, dest_path, 0644U) == PKG_OK ? 0 : -1;
    }
    if (strncmp(url, "http://", 7U) != 0 && strncmp(url, "https://", 8U) != 0) {
        return -1;
    }

    const char *argv[12];
    size_t argc = 0U;

    argv[argc++] = "/bin/httpget";
    argv[argc++] = "-w";
    argv[argc++] = "30";
    if (opts != NULL && opts->insecure) {
        argv[argc++] = "-k";
    }
    if (opts != NULL && opts->cacert_path != NULL && opts->cacert_path[0] != '\0') {
        argv[argc++] = "--cacert";
        argv[argc++] = opts->cacert_path;
    }
    argv[argc++] = "-o";
    argv[argc++] = dest_path;
    argv[argc++] = "--";
    argv[argc++] = url;
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            (void)close(devnull);
        }
        (void)execv("/bin/httpget", (char *const *)(uintptr_t)argv);
        _exit(127);
    }

    int status = 0;
    for (;;) {
        pid_t w = waitpid(pid, &status, 0);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        break;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static bool load_repo_url(
    const struct pkg_config *cfg,
    const char *cli_url,
    char out[PKG_LINE_MAX]
)
{
    if (cli_url != NULL && cli_url[0] != '\0') {
        return pkg_fmt_path(out, PKG_LINE_MAX, "%s", cli_url);
    }
    const char *env_repo = getenv("PKG_REPOS");
    if (env_repo != NULL && env_repo[0] != '\0') {
        return pkg_fmt_path(out, PKG_LINE_MAX, "%s", env_repo);
    }

    char conf_path[PKG_PATH_MAX];
    char *buf = NULL;
    if (!pkg_fmt_path(conf_path, sizeof(conf_path), "%s/repositories.conf", cfg->pkgin_dir)) {
        return false;
    }
    if (pkg_read_entire_file(conf_path, 8192U, &buf, NULL) != PKG_OK) {
        return false;
    }
    const char *p = buf;
    bool found = false;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
        while (len > 0U && (p[len - 1U] == '\r' || p[len - 1U] == ' ' || p[len - 1U] == '\t')) {
            --len;
        }
        while (len > 0U && (*p == ' ' || *p == '\t')) {
            ++p;
            --len;
        }
        if (len > 0U && p[0] != '#' && len < PKG_LINE_MAX) {
            memcpy(out, p, len);
            out[len] = '\0';
            found = true;
            break;
        }
        p = nl != NULL ? (nl + 1) : (p + strlen(p));
    }
    free(buf);
    return found;
}

static bool contains_icase(const char *hay, const char *needle)
{
    size_t nlen;

    if (needle == NULL || needle[0] == '\0') {
        return true;
    }
    if (hay == NULL) {
        return false;
    }
    nlen = strlen(needle);
    for (const char *p = hay; *p != '\0'; ++p) {
        size_t i = 0U;
        while (i < nlen && p[i] != '\0'
               && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

/* ==================== pkg_create ==================== */

static int cmd_pkg_create(int argc, char **argv)
{
    struct pkg_create_spec spec;
    const char *deps[PKG_DEPS_MAX];
    const char *cfls[PKG_CFLS_MAX];
    const char *out_tgz = NULL;

    memset(&spec, 0, sizeof(spec));
    spec.prefix = "/usr/pkg";
    spec.deps = deps;
    spec.conflicts = cfls;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if ((strcmp(a, "-n") == 0) && i + 1 < argc) {
            spec.full_name = argv[++i];
        } else if ((strcmp(a, "-c") == 0) && i + 1 < argc) {
            spec.comment = argv[++i];
        } else if ((strcmp(a, "-d") == 0) && i + 1 < argc) {
            spec.desc = argv[++i];
        } else if ((strcmp(a, "-p") == 0) && i + 1 < argc) {
            spec.prefix = argv[++i];
        } else if ((strcmp(a, "-s") == 0) && i + 1 < argc) {
            spec.stage_dir = argv[++i];
        } else if ((strcmp(a, "-D") == 0 || strcmp(a, "-P") == 0) && i + 1 < argc) {
            if (spec.dep_count >= PKG_DEPS_MAX) {
                (void)fprintf(stderr, "pkg_create: too many dependencies\n");
                return 1;
            }
            deps[spec.dep_count++] = argv[++i];
        } else if ((strcmp(a, "-C") == 0) && i + 1 < argc) {
            if (spec.conflict_count >= PKG_CFLS_MAX) {
                (void)fprintf(stderr, "pkg_create: too many conflicts\n");
                return 1;
            }
            cfls[spec.conflict_count++] = argv[++i];
        } else if (a[0] == '-') {
            (void)fprintf(stderr, "pkg_create: unknown option '%s'\n", a);
            return 2;
        } else if (out_tgz == NULL) {
            out_tgz = a;
        } else {
            (void)fprintf(stderr, "pkg_create: unexpected argument '%s'\n", a);
            return 2;
        }
    }
    if (spec.full_name == NULL || spec.stage_dir == NULL || out_tgz == NULL) {
        (void)fprintf(
            stderr,
            "usage: pkg_create -n <name-ver> -s <stage_dir> [-p <prefix>] [-c <comment>] [-d <desc>] [-D <dep>]... [-C <cfl>]... <out.tgz>\n"
        );
        return 2;
    }
    enum pkg_error rc = pkg_create(&spec, out_tgz, stderr);
    return rc == PKG_OK ? 0 : 1;
}

/* ==================== pkg_add ==================== */

static int cmd_pkg_add(int argc, char **argv)
{
    struct pkg_config cfg;
    bool opt_upgrade = false;
    bool opt_auto = false;
    bool opt_force = false;
    int first_arg = 1;

    if (!init_cfg_from_env(&cfg, "pkg_add", false)) {
        return 2;
    }
    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "--") == 0) {
            ++first_arg;
            break;
        }
        if (strcmp(a, "-u") == 0) {
            opt_upgrade = true;
        } else if (strcmp(a, "-A") == 0) {
            opt_auto = true;
        } else if (strcmp(a, "-f") == 0) {
            opt_force = true;
        } else if (strcmp(a, "-K") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.db_dir, argv[++first_arg], "pkg_add", "-K")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else if (strcmp(a, "-p") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.prefix, argv[++first_arg], "pkg_add", "-p")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else {
            (void)fprintf(stderr, "pkg_add: unknown option '%s'\n", a);
            return 2;
        }
        ++first_arg;
    }
    if (first_arg >= argc) {
        (void)fprintf(stderr, "usage: pkg_add [-u] [-A] [-f] [-K dbdir] [-p prefix] <pkg.tgz>...\n");
        return 2;
    }
    for (int i = first_arg; i < argc; ++i) {
        enum pkg_error rc = pkg_add(&cfg, argv[i], opt_upgrade, opt_auto, opt_force, stderr);
        if (rc != PKG_OK) {
            return 1;
        }
    }
    return 0;
}

/* ==================== pkg_info ==================== */

static int print_tgz_summary(const char *tgz_path)
{
    char tmp_dir[PKG_PATH_MAX];
    char sha[PKG_HASH_HEX_LEN + 1];
    struct stat st;
    struct pkg_manifest *m = NULL;
    char *raw_c = NULL;
    char *raw_cm = NULL;
    char *raw_d = NULL;
    char *raw_bi = NULL;
    enum pkg_error rc;

    if (stat(tgz_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)fprintf(stderr, "pkg_info: cannot stat '%s'\n", tgz_path);
        return 1;
    }
    rc = pkg_sha256_file(tgz_path, sha);
    if (rc != PKG_OK) {
        (void)fprintf(stderr, "pkg_info: cannot hash '%s'\n", tgz_path);
        return 1;
    }
    const char *tb = getenv("TMPDIR");
    if (tb == NULL || tb[0] == '\0') {
        tb = "/tmp";
    }
    if (!pkg_fmt_path(tmp_dir, sizeof(tmp_dir), "%s/pkg-info-x-XXXXXX", tb)
        || mkdtemp(tmp_dir) == NULL) {
        (void)fprintf(stderr, "pkg_info: cannot create temp dir in '%s'\n", tb);
        return 1;
    }
    m = calloc(1U, sizeof(*m));
    if (m == NULL) {
        pkg_rm_rf(tmp_dir);
        return 1;
    }
    rc = pkg_extract_and_verify_tgz(tgz_path, tmp_dir, m, &raw_c, &raw_cm, &raw_d, &raw_bi, stderr);
    pkg_rm_rf(tmp_dir);
    free(raw_c);
    free(raw_cm);
    free(raw_d);
    free(raw_bi);
    if (rc != PKG_OK) {
        free(m);
        return 1;
    }

    const char *fname = base_progname(tgz_path);
    (void)printf("PKGNAME=%s\n", m->full_name);
    (void)printf("COMMENT=%s\n", m->comment[0] != '\0' ? m->comment : m->full_name);
    (void)printf("MACHINE_ARCH=riscv64\n");
    for (size_t i = 0U; i < m->dep_count; ++i) {
        (void)printf("DEPENDS=%s\n", m->deps[i]);
    }
    for (size_t i = 0U; i < m->conflict_count; ++i) {
        (void)printf("CONFLICTS=%s\n", m->conflicts[i]);
    }
    (void)printf("FILE_NAME=%s\n", fname);
    (void)printf("FILE_SIZE=%llu\n", (unsigned long long)st.st_size);
    (void)printf("FILE_SHA256=%s\n\n", sha);
    pkg_manifest_free(m);
    free(m);
    return 0;
}

static int cmd_pkg_info(int argc, char **argv)
{
    struct pkg_config cfg;
    bool opt_all = false;
    bool opt_files = false;
    bool opt_quiet = false;
    bool opt_reqby = false;
    bool opt_deps = false;
    bool opt_comment = false;
    bool opt_desc = false;
    bool opt_summary = false;
    const char *opt_exists = NULL;
    int first_arg = 1;

    if (!init_cfg_from_env(&cfg, "pkg_info", false)) {
        return 2;
    }
    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "--") == 0) {
            ++first_arg;
            break;
        }
        if (strcmp(a, "-a") == 0) opt_all = true;
        else if (strcmp(a, "-L") == 0) opt_files = true;
        else if (strcmp(a, "-q") == 0) opt_quiet = true;
        else if (strcmp(a, "-R") == 0) opt_reqby = true;
        else if (strcmp(a, "-n") == 0) opt_deps = true;
        else if (strcmp(a, "-c") == 0) opt_comment = true;
        else if (strcmp(a, "-d") == 0) opt_desc = true;
        else if (strcmp(a, "-X") == 0) opt_summary = true;
        else if (strcmp(a, "-e") == 0 && first_arg + 1 < argc) opt_exists = argv[++first_arg];
        else if (strcmp(a, "-K") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.db_dir, argv[++first_arg], "pkg_info", "-K")) {
                return 2;
            }
        } else if (strcmp(a, "-p") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.prefix, argv[++first_arg], "pkg_info", "-p")) {
                return 2;
            }
        } else {
            (void)fprintf(stderr, "pkg_info: unknown option '%s'\n", a);
            return 2;
        }
        ++first_arg;
    }

    if (opt_summary) {
        if (first_arg >= argc) {
            (void)fprintf(stderr, "usage: pkg_info -X <pkg.tgz>...\n");
            return 2;
        }
        for (int i = first_arg; i < argc; ++i) {
            if (print_tgz_summary(argv[i]) != 0) {
                return 1;
            }
        }
        return 0;
    }

    struct pkg_manifest *m = calloc(1U, sizeof(*m));
    if (m == NULL) {
        return 1;
    }

    if (opt_exists != NULL) {
        if (pkg_db_load(&cfg, opt_exists, m, NULL, NULL) == PKG_OK) {
            if (!opt_quiet) {
                (void)printf("%s\n", m->full_name);
            }
            pkg_manifest_free(m);
            free(m);
            return 0;
        }
        free(m);
        return 1;
    }

    if (first_arg >= argc || opt_all) {
        char (*names)[PKG_NAME_MAX] = calloc(PKG_DB_MAX, PKG_NAME_MAX);
        size_t count = 0U;
        if (names == NULL) {
            free(m);
            return 1;
        }
        if (pkg_db_list(&cfg, names, &count) != PKG_OK) {
            free(names);
            free(m);
            return 1;
        }
        for (size_t i = 0U; i < count; ++i) {
            if (opt_quiet) {
                (void)printf("%s\n", names[i]);
            } else if (pkg_db_load(&cfg, names[i], m, NULL, NULL) == PKG_OK) {
                (void)printf("%-24s %s\n", m->full_name, m->comment);
                pkg_manifest_free(m);
            } else {
                (void)printf("%s\n", names[i]);
            }
        }
        free(names);
        free(m);
        return 0;
    }

    char (*req_by)[PKG_NAME_MAX] = calloc(PKG_DB_MAX, PKG_NAME_MAX);
    if (req_by == NULL) {
        free(m);
        return 1;
    }
    for (int i = first_arg; i < argc; ++i) {
        size_t req_count = 0U;
        if (pkg_db_load(&cfg, argv[i], m, req_by, &req_count) != PKG_OK) {
            (void)fprintf(stderr, "pkg_info: package '%s' not installed\n", argv[i]);
            free(req_by);
            free(m);
            return 1;
        }
        if (opt_files) {
            const char *pfx = pkg_effective_prefix(&cfg, m);
            if (!opt_quiet) {
                (void)printf("Files for %s:\n", m->full_name);
            }
            for (size_t f = 0U; f < m->file_count; ++f) {
                (void)printf("%s/%s\n", pfx, m->files[f].rel_path);
            }
        } else if (opt_reqby) {
            if (!opt_quiet) {
                (void)printf("Required by for %s:\n", m->full_name);
            }
            for (size_t r = 0U; r < req_count; ++r) {
                (void)printf("%s\n", req_by[r]);
            }
        } else if (opt_deps) {
            if (!opt_quiet) {
                (void)printf("Requires for %s:\n", m->full_name);
            }
            for (size_t d = 0U; d < m->dep_count; ++d) {
                (void)printf("%s\n", m->deps[d]);
            }
        } else if (opt_comment) {
            (void)printf("%s\n", m->comment);
        } else if (opt_desc) {
            (void)printf("%s", m->desc[0] != '\0' ? m->desc : m->comment);
            if (m->desc[0] == '\0' || m->desc[strlen(m->desc) - 1U] != '\n') {
                (void)putchar('\n');
            }
        } else {
            (void)printf("Information for %s:\n", m->full_name);
            (void)printf("Comment:\n%s\n", m->comment);
            if (m->automatic) {
                (void)printf("Automatic: yes\n");
            }
            if (m->dep_count > 0U) {
                (void)printf("Requires:\n");
                for (size_t d = 0U; d < m->dep_count; ++d) {
                    (void)printf("  %s\n", m->deps[d]);
                }
            }
            if (req_count > 0U) {
                (void)printf("Required by:\n");
                for (size_t r = 0U; r < req_count; ++r) {
                    (void)printf("  %s\n", req_by[r]);
                }
            }
            if (m->desc[0] != '\0') {
                (void)printf("Description:\n%s", m->desc);
                if (m->desc[strlen(m->desc) - 1U] != '\n') {
                    (void)putchar('\n');
                }
            }
        }
        pkg_manifest_free(m);
    }
    free(req_by);
    free(m);
    return 0;
}

/* ==================== pkg_delete ==================== */

static int cmd_pkg_delete(int argc, char **argv)
{
    struct pkg_config cfg;
    bool opt_force = false;
    int first_arg = 1;

    if (!init_cfg_from_env(&cfg, "pkg_delete", false)) {
        return 2;
    }
    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "--") == 0) {
            ++first_arg;
            break;
        }
        if (strcmp(a, "-f") == 0) {
            opt_force = true;
        } else if (strcmp(a, "-K") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.db_dir, argv[++first_arg], "pkg_delete", "-K")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else if (strcmp(a, "-p") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.prefix, argv[++first_arg], "pkg_delete", "-p")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else {
            (void)fprintf(stderr, "pkg_delete: unknown option '%s'\n", a);
            return 2;
        }
        ++first_arg;
    }
    if (first_arg >= argc) {
        (void)fprintf(stderr, "usage: pkg_delete [-f] [-K dbdir] [-p prefix] <pkg>...\n");
        return 2;
    }
    for (int i = first_arg; i < argc; ++i) {
        if (pkg_delete(&cfg, argv[i], opt_force, stderr) != PKG_OK) {
            return 1;
        }
    }
    return 0;
}

/* ==================== pkg_admin ==================== */

static int cmd_pkg_admin(int argc, char **argv)
{
    struct pkg_config cfg;
    int first_arg = 1;

    if (!init_cfg_from_env(&cfg, "pkg_admin", false)) {
        return 2;
    }
    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "-K") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.db_dir, argv[++first_arg], "pkg_admin", "-K")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else if (strcmp(a, "-p") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.prefix, argv[++first_arg], "pkg_admin", "-p")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, false);
        } else {
            (void)fprintf(stderr, "pkg_admin: unknown option '%s'\n", a);
            return 2;
        }
        ++first_arg;
    }
    if (first_arg >= argc || strcmp(argv[first_arg], "check") != 0) {
        (void)fprintf(stderr, "usage: pkg_admin [-K dbdir] [-p prefix] check [pkg]\n");
        return 2;
    }
    const char *query = (first_arg + 1 < argc) ? argv[first_arg + 1] : NULL;
    size_t checked = 0U;
    size_t errors = 0U;
    enum pkg_error rc = pkg_admin_check(&cfg, query, &checked, &errors, stderr);
    (void)printf("Checked %zu files, %zu errors.\n", checked, errors);
    return rc == PKG_OK ? 0 : 1;
}

/* ==================== pkgin ==================== */

static int cmd_pkgin(int argc, char **argv)
{
    struct pkg_config cfg;
    struct http_fetch_opts fopts;
    const char *cli_repo = NULL;
    bool opt_force = false;
    int first_arg = 1;

    if (!init_cfg_from_env(&cfg, "pkgin", true)) {
        return 2;
    }
    memset(&fopts, 0, sizeof(fopts));
    fopts.cacert_path = getenv("PKGIN_CACERT");

    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "--") == 0) {
            ++first_arg;
            break;
        }
        if (strcmp(a, "-y") == 0) {
            /* Non-interactive confirmation accepted by default. */
        } else if (strcmp(a, "-f") == 0) {
            opt_force = true;
        } else if (strcmp(a, "-k") == 0) {
            fopts.insecure = true;
        } else if (strcmp(a, "--cacert") == 0 && first_arg + 1 < argc) {
            fopts.cacert_path = argv[++first_arg];
        } else if (strcmp(a, "-R") == 0 && first_arg + 1 < argc) {
            cli_repo = argv[++first_arg];
        } else if (strcmp(a, "-K") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.db_dir, argv[++first_arg], "pkgin", "-K")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, true);
        } else if (strcmp(a, "-p") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.prefix, argv[++first_arg], "pkgin", "-p")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, true);
        } else if (strcmp(a, "-D") == 0 && first_arg + 1 < argc) {
            if (!set_cfg_abs_path(cfg.pkgin_dir, argv[++first_arg], "pkgin", "-D")) {
                return 2;
            }
            refresh_root_enforcement(&cfg, true);
        } else {
            (void)fprintf(stderr, "pkgin: unknown option '%s'\n", a);
            return 2;
        }
        ++first_arg;
    }

    if (first_arg >= argc) {
        (void)fprintf(
            stderr,
            "usage: pkgin [-y] [-f] [-k] [--cacert file] [-R repo_url] <update|avail|search|list|show-deps|install|upgrade|remove|autoremove> [args...]\n"
        );
        return 2;
    }

    const char *sub = argv[first_arg++];
    while (first_arg < argc && argv[first_arg][0] == '-') {
        const char *a = argv[first_arg];
        if (strcmp(a, "--") == 0) {
            ++first_arg;
            break;
        }
        if (strcmp(a, "-y") == 0) {
            ++first_arg;
        } else if (strcmp(a, "-f") == 0) {
            opt_force = true;
            ++first_arg;
        } else {
            break;
        }
    }
    if (strcmp(sub, "update") == 0 || strcmp(sub, "up") == 0) {
        char repo_url[PKG_LINE_MAX];
        if (!load_repo_url(&cfg, cli_repo, repo_url)) {
            (void)fprintf(stderr, "pkgin: no repository URL configured (set PKG_REPOS, -R, or %s/repositories.conf)\n",
                          cfg.pkgin_dir);
            return 1;
        }
        enum pkg_error rc = pkgin_update(&cfg, repo_url, pkg_http_fetch, &fopts, stderr);
        if (rc == PKG_OK) {
            (void)printf("updated repository metadata from %s\n", repo_url);
        }
        return rc == PKG_OK ? 0 : 1;
    }

    if (strcmp(sub, "avail") == 0 || strcmp(sub, "av") == 0
        || strcmp(sub, "search") == 0 || strcmp(sub, "se") == 0) {
        char sum_path[PKG_PATH_MAX];
        struct pkg_summary_list repo;
        const char *needle = NULL;
        bool is_search = (strcmp(sub, "search") == 0 || strcmp(sub, "se") == 0);

        if (is_search) {
            if (first_arg >= argc) {
                (void)fprintf(stderr, "usage: pkgin search <pattern>\n");
                return 2;
            }
            needle = argv[first_arg];
        }
        if (!pkg_fmt_path(sum_path, sizeof(sum_path), "%s/pkg_summary", cfg.pkgin_dir)
            || pkg_summary_load_file(sum_path, &repo) != PKG_OK) {
            (void)fprintf(stderr, "pkgin: cannot load %s (run 'pkgin update' first)\n", sum_path);
            return 1;
        }
        size_t matched = 0U;
        for (size_t i = 0U; i < repo.count; ++i) {
            const struct pkg_summary_entry *e = &repo.items[i];
            if (!is_search || contains_icase(e->full_name, needle)
                || contains_icase(e->comment, needle)) {
                (void)printf("%-24s %s\n", e->full_name, e->comment);
                ++matched;
            }
        }
        pkg_summary_free(&repo);
        return (is_search && matched == 0U) ? 1 : 0;
    }

    if (strcmp(sub, "list") == 0 || strcmp(sub, "ls") == 0) {
        char (*names)[PKG_NAME_MAX] = calloc(PKG_DB_MAX, PKG_NAME_MAX);
        struct pkg_manifest *m = calloc(1U, sizeof(*m));
        size_t count = 0U;
        if (names == NULL || m == NULL) {
            free(names);
            free(m);
            return 1;
        }
        if (pkg_db_list(&cfg, names, &count) != PKG_OK) {
            free(names);
            free(m);
            return 1;
        }
        for (size_t i = 0U; i < count; ++i) {
            if (pkg_db_load(&cfg, names[i], m, NULL, NULL) == PKG_OK) {
                (void)printf("%-24s %s\n", m->full_name, m->comment);
                pkg_manifest_free(m);
            }
        }
        free(names);
        free(m);
        return 0;
    }

    if (strcmp(sub, "show-deps") == 0 || strcmp(sub, "sd") == 0) {
        if (first_arg >= argc) {
            (void)fprintf(stderr, "usage: pkgin show-deps <pkg>\n");
            return 2;
        }
        char sum_path[PKG_PATH_MAX];
        struct pkg_summary_list repo;
        if (pkg_fmt_path(sum_path, sizeof(sum_path), "%s/pkg_summary", cfg.pkgin_dir)
            && pkg_summary_load_file(sum_path, &repo) == PKG_OK) {
            for (size_t i = 0U; i < repo.count; ++i) {
                const struct pkg_summary_entry *e = &repo.items[i];
                if (strcmp(e->full_name, argv[first_arg]) == 0
                    || strcmp(e->base_name, argv[first_arg]) == 0) {
                    (void)printf("direct dependencies for %s:\n", e->full_name);
                    for (size_t d = 0U; d < e->dep_count; ++d) {
                        (void)printf("  %s\n", e->deps[d]);
                    }
                    pkg_summary_free(&repo);
                    return 0;
                }
            }
            pkg_summary_free(&repo);
        }
        struct pkg_manifest *m = calloc(1U, sizeof(*m));
        if (m != NULL && pkg_db_load(&cfg, argv[first_arg], m, NULL, NULL) == PKG_OK) {
            (void)printf("direct dependencies for %s:\n", m->full_name);
            for (size_t d = 0U; d < m->dep_count; ++d) {
                (void)printf("  %s\n", m->deps[d]);
            }
            pkg_manifest_free(m);
            free(m);
            return 0;
        }
        free(m);
        (void)fprintf(stderr, "pkgin: package '%s' not found\n", argv[first_arg]);
        return 1;
    }

    if (strcmp(sub, "install") == 0 || strcmp(sub, "in") == 0) {
        char repo_url[PKG_LINE_MAX];
        if (first_arg >= argc) {
            (void)fprintf(stderr, "usage: pkgin install <pkg>...\n");
            return 2;
        }
        if (!load_repo_url(&cfg, cli_repo, repo_url)) {
            (void)fprintf(stderr, "pkgin: no repository URL configured\n");
            return 1;
        }
        const char *const *queries = (const char *const *)(argv + first_arg);
        enum pkg_error rc = pkgin_install(
            &cfg, repo_url, queries, (size_t)(argc - first_arg),
            pkg_http_fetch, &fopts, stdout, stderr
        );
        return rc == PKG_OK ? 0 : 1;
    }

    if (strcmp(sub, "upgrade") == 0 || strcmp(sub, "ug") == 0
        || strcmp(sub, "full-upgrade") == 0 || strcmp(sub, "fug") == 0) {
        char repo_url[PKG_LINE_MAX];
        if (!load_repo_url(&cfg, cli_repo, repo_url)) {
            (void)fprintf(stderr, "pkgin: no repository URL configured\n");
            return 1;
        }
        const char *const *queries = (first_arg < argc)
            ? (const char *const *)(argv + first_arg) : NULL;
        size_t qcount = (first_arg < argc) ? (size_t)(argc - first_arg) : 0U;
        enum pkg_error rc = pkgin_upgrade(
            &cfg, repo_url, queries, qcount,
            pkg_http_fetch, &fopts, stdout, stderr
        );
        return rc == PKG_OK ? 0 : 1;
    }

    if (strcmp(sub, "remove") == 0 || strcmp(sub, "rm") == 0) {
        if (first_arg >= argc) {
            (void)fprintf(stderr, "usage: pkgin remove <pkg>...\n");
            return 2;
        }
        const char *const *queries = (const char *const *)(argv + first_arg);
        enum pkg_error rc = pkgin_remove(
            &cfg, queries, (size_t)(argc - first_arg), opt_force, stdout, stderr
        );
        return rc == PKG_OK ? 0 : 1;
    }

    if (strcmp(sub, "autoremove") == 0 || strcmp(sub, "ar") == 0) {
        size_t removed = 0U;
        enum pkg_error rc = pkgin_autoremove(&cfg, &removed, stdout, stderr);
        if (rc == PKG_OK && removed == 0U) {
            (void)printf("nothing to autoremove\n");
        }
        return rc == PKG_OK ? 0 : 1;
    }

    (void)fprintf(stderr, "pkgin: unknown command '%s'\n", sub);
    return 2;
}

int main(int argc, char **argv)
{
    const char *prog = base_progname(argc > 0 ? argv[0] : "pkg");

    if (strcmp(prog, "pkg") == 0) {
        if (argc < 2) {
            (void)fprintf(
                stderr,
                "usage: pkg <pkg_create|pkg_add|pkg_info|pkg_delete|pkg_admin|pkgin> [args...]\n"
            );
            return 2;
        }
        prog = argv[1];
        --argc;
        ++argv;
    }

    if (strcmp(prog, "pkg_create") == 0 || strcmp(prog, "create") == 0) {
        return cmd_pkg_create(argc, argv);
    }
    if (strcmp(prog, "pkg_add") == 0 || strcmp(prog, "add") == 0) {
        return cmd_pkg_add(argc, argv);
    }
    if (strcmp(prog, "pkg_info") == 0 || strcmp(prog, "info") == 0) {
        return cmd_pkg_info(argc, argv);
    }
    if (strcmp(prog, "pkg_delete") == 0 || strcmp(prog, "delete") == 0) {
        return cmd_pkg_delete(argc, argv);
    }
    if (strcmp(prog, "pkg_admin") == 0 || strcmp(prog, "admin") == 0) {
        return cmd_pkg_admin(argc, argv);
    }
    if (strcmp(prog, "pkgin") == 0) {
        return cmd_pkgin(argc, argv);
    }
    (void)fprintf(stderr, "pkg: unknown command '%s'\n", prog);
    return 2;
}
