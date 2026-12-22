#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "lib/pkg/pkg_internal.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

static void write_text_file(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    assert(fd >= 0);
    size_t len = strlen(text);
    ssize_t w = write(fd, text, len);
    assert(w == (ssize_t)len);
    assert(chmod(path, mode) == 0);
    assert(close(fd) == 0);
}

static void read_text_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    ssize_t n = read(fd, buf, cap - 1U);
    assert(n >= 0);
    buf[n] = '\0';
    assert(close(fd) == 0);
}

static void mk_dir(const char *path)
{
    if (mkdir(path, 0755) != 0) {
        assert(errno == EEXIST);
    }
}

static void write_raw_ustar_entry(
    gzFile gz,
    const char *name,
    char typeflag,
    unsigned mode,
    const char *data,
    const char *linkname
)
{
    uint8_t hdr[512];
    size_t len = data != NULL ? strlen(data) : 0U;
    uint64_t sum = 0U;

    memset(hdr, 0, sizeof(hdr));
    (void)snprintf((char *)hdr, 100U, "%s", name);
    (void)snprintf((char *)(hdr + 100U), 8U, "%07o", mode);
    (void)snprintf((char *)(hdr + 108U), 8U, "%07o", 0U);
    (void)snprintf((char *)(hdr + 116U), 8U, "%07o", 0U);
    (void)snprintf((char *)(hdr + 124U), 12U, "%011llo", (unsigned long long)len);
    (void)snprintf((char *)(hdr + 136U), 12U, "%011o", 0U);
    memset(hdr + 148U, ' ', 8U);
    hdr[156U] = (uint8_t)typeflag;
    if (linkname != NULL) {
        (void)snprintf((char *)(hdr + 157U), 100U, "%s", linkname);
    }
    memcpy(hdr + 257U, "ustar", 6U);
    hdr[263U] = '0';
    hdr[264U] = '0';
    for (size_t i = 0U; i < 512U; ++i) {
        sum += hdr[i];
    }
    (void)snprintf((char *)(hdr + 148U), 7U, "%06llo", (unsigned long long)sum);
    hdr[154U] = '\0';
    hdr[155U] = ' ';
    assert(gzwrite(gz, hdr, sizeof(hdr)) == (int)sizeof(hdr));
    if (len > 0U) {
        assert(gzwrite(gz, data, (unsigned)len) == (int)len);
        size_t rem = len % 512U;
        if (rem != 0U) {
            uint8_t pad[512];
            memset(pad, 0, sizeof(pad));
            assert(gzwrite(gz, pad, (unsigned)(512U - rem)) == (int)(512U - rem));
        }
    }
}

static void write_ustar_eof(gzFile gz)
{
    uint8_t eof[1024];
    memset(eof, 0, sizeof(eof));
    assert(gzwrite(gz, eof, sizeof(eof)) == (int)sizeof(eof));
}

static void test_sha256_vectors(void)
{
    struct pkg_sha256_ctx ctx;
    uint8_t digest[32];
    char hex[PKG_HASH_HEX_LEN + 1];

    pkg_sha256_init(&ctx);
    pkg_sha256_final(&ctx, digest);
    pkg_sha256_to_hex(digest, hex);
    assert(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    pkg_sha256_init(&ctx);
    pkg_sha256_update(&ctx, "abc", 3U);
    pkg_sha256_final(&ctx, digest);
    pkg_sha256_to_hex(digest, hex);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
}

static void test_names_versions_and_paths(void)
{
    char base[PKG_NAME_MAX];
    char ver[PKG_NAME_MAX];
    char clean[PKG_PATH_MAX];

    assert(pkg_split_name("zlib-1.3.1", base, sizeof(base), ver, sizeof(ver)));
    assert(strcmp(base, "zlib") == 0 && strcmp(ver, "1.3.1") == 0);
    assert(pkg_split_name("my-cool-pkg-2.0nb3", base, sizeof(base), ver, sizeof(ver)));
    assert(strcmp(base, "my-cool-pkg") == 0 && strcmp(ver, "2.0nb3") == 0);
    assert(!pkg_split_name("noversion", base, sizeof(base), ver, sizeof(ver)));
    assert(!pkg_split_name("../evil-1.0", base, sizeof(base), ver, sizeof(ver)));
    assert(!pkg_split_name("a/b-1.0", base, sizeof(base), ver, sizeof(ver)));
    assert(!pkg_split_name("foo-bar", base, sizeof(base), ver, sizeof(ver)));

    assert(pkg_dewey_cmp("1.2", "1.10") < 0);
    assert(pkg_dewey_cmp("1.0", "1.0.0") == 0);
    assert(pkg_dewey_cmp("1.0alpha1", "1.0beta1") < 0);
    assert(pkg_dewey_cmp("1.0beta2", "1.0rc1") < 0);
    assert(pkg_dewey_cmp("1.0rc1", "1.0") < 0);
    assert(pkg_dewey_cmp("1.0", "1.0nb1") < 0);
    assert(pkg_dewey_cmp("1.0nb1", "1.0nb2") < 0);
    assert(pkg_dewey_cmp("1.0nb9", "1.0.1") < 0);
    assert(pkg_dewey_cmp("3.49.1", "3.9.0") > 0);
    /* NetBSD Dewey ordering: pl == '.', 0 < letter < 1, strict weak ordering. */
    assert(pkg_dewey_cmp("1.0pl1", "1.0.1") == 0);
    assert(pkg_dewey_cmp("1.0pl2", "1.0.2") == 0);
    assert(pkg_dewey_cmp("1.0pl2", "1.0.1") > 0);
    assert(pkg_dewey_cmp("1.0a", "1.0.1") < 0);
    assert(pkg_dewey_cmp("1.0.0", "1.0a") < 0);
    assert(pkg_dewey_cmp("99999999999999999999", "9999999999999999999") >= 0);

    static const char *const k_ordered[] = {
        "1.0alpha1", "1.0beta1", "1.0rc1", "1.0", "1.0.0.1",
        "1.0a", "1.0b", "1.0.1", "1.0pl2", "1.0.3",
    };
    size_t n_ord = sizeof(k_ordered) / sizeof(k_ordered[0]);
    for (size_t i = 0U; i < n_ord; ++i) {
        assert(pkg_dewey_cmp(k_ordered[i], k_ordered[i]) == 0);
        for (size_t j = i + 1U; j < n_ord; ++j) {
            assert(pkg_dewey_cmp(k_ordered[i], k_ordered[j]) < 0);
            assert(pkg_dewey_cmp(k_ordered[j], k_ordered[i]) > 0);
        }
    }

    /* Canonical absolute path parsing collapses repeated slashes and rejects '..'. */
    assert(pkg_parse_abs_prefix("//var//db/pkg/", clean, sizeof(clean)));
    assert(strcmp(clean, "/var/db/pkg") == 0);
    assert(pkg_parse_abs_prefix("/usr///pkg//", clean, sizeof(clean)));
    assert(strcmp(clean, "/usr/pkg") == 0);
    assert(!pkg_parse_abs_prefix("/usr/../etc", clean, sizeof(clean)));
    assert(!pkg_parse_abs_prefix("relative/path", clean, sizeof(clean)));

    /* Strict pkg_summary validation rejects malformed FILE_NAME, FILE_SIZE, and empty DEPENDS. */
    struct pkg_summary_list bad_sum;
    assert(pkg_summary_parse(
        "PKGNAME=a-1.0\nFILE_NAME=.\nFILE_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n",
        &bad_sum) == PKG_ERR_INVALID);
    assert(pkg_summary_parse(
        "PKGNAME=a-1.0\nFILE_NAME=foo?q=1\nFILE_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n",
        &bad_sum) == PKG_ERR_INVALID);
    assert(pkg_summary_parse(
        "PKGNAME=a-1.0\nDEPENDS=\nFILE_NAME=a-1.0.tgz\nFILE_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n",
        &bad_sum) == PKG_ERR_INVALID);
    assert(pkg_summary_parse(
        "PKGNAME=a-1.0\nFILE_SIZE=-5\nFILE_NAME=a-1.0.tgz\nFILE_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n",
        &bad_sum) == PKG_ERR_INVALID);
    assert(pkg_summary_parse(
        "PKGNAME=a-1.0\nFILE_SIZE=99999999999999999999999999999\nFILE_NAME=a-1.0.tgz\nFILE_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n",
        &bad_sum) == PKG_ERR_INVALID);

    assert(pkg_pattern_match("lua-5.4.7", "lua-5.4.7"));
    assert(pkg_pattern_match("lua-*", "lua-5.4.7"));
    assert(!pkg_pattern_match("lua-*", "luajit-2.1"));
    assert(pkg_pattern_match("zlib>=1.2.11<2.0", "zlib-1.3.1"));
    assert(!pkg_pattern_match("zlib>=1.2.11<1.3.1", "zlib-1.3.1"));
    assert(pkg_pattern_match("zlib==1.3.1", "zlib-1.3.1"));
    assert(pkg_pattern_match("zlib!=1.3.0", "zlib-1.3.1"));

    assert(pkg_parse_rel_path("./bin/lua", clean, sizeof(clean)));
    assert(strcmp(clean, "bin/lua") == 0);
    assert(!pkg_parse_rel_path("/etc/passwd", clean, sizeof(clean)));
    assert(!pkg_parse_rel_path("../escape", clean, sizeof(clean)));
    assert(!pkg_parse_rel_path("bin/../etc/passwd", clean, sizeof(clean)));
    assert(!pkg_parse_rel_path("bin\\evil", clean, sizeof(clean)));

    assert(pkg_parse_symlink_target("lib/libz.so", "libz.so.1.3.1"));
    assert(pkg_parse_symlink_target("lib/foo", "../bin/bar"));
    assert(!pkg_parse_symlink_target("lib/foo", "../../etc/passwd"));
    assert(!pkg_parse_symlink_target("lib/foo", "/bin/sh"));
    assert(!pkg_parse_symlink_target("bin/foo", "sub/../../etc/passwd"));
}

static void test_create_add_check_upgrade_delete(const char *root)
{
    struct pkg_config cfg;
    char p1_stage[PKG_PATH_MAX];
    char p1_bin[PKG_PATH_MAX];
    char p1_lib[PKG_PATH_MAX];
    char p2_stage[PKG_PATH_MAX];
    char p2_bin[PKG_PATH_MAX];
    char app_stage[PKG_PATH_MAX];
    char app_bin[PKG_PATH_MAX];
    char cfl_stage[PKG_PATH_MAX];
    char cfl_bin[PKG_PATH_MAX];
    char tgz_lib1[PKG_PATH_MAX];
    char tgz_lib2[PKG_PATH_MAX];
    char tgz_app[PKG_PATH_MAX];
    char tgz_cfl[PKG_PATH_MAX];
    char file_p[PKG_PATH_MAX];
    char link_p[PKG_PATH_MAX];
    char buf[128];

    pkg_config_init_default(&cfg);
    cfg.enforce_root = false;
    (void)snprintf(cfg.db_dir, sizeof(cfg.db_dir), "%s/db", root);
    (void)snprintf(cfg.prefix, sizeof(cfg.prefix), "%s/usr_pkg", root);
    (void)snprintf(cfg.pkgin_dir, sizeof(cfg.pkgin_dir), "%s/pkgin", root);

    /* Stage libdemo-1.0 with a regular executable + symlink + obsolete file. */
    (void)snprintf(p1_stage, sizeof(p1_stage), "%s/st_lib1", root);
    (void)snprintf(p1_bin, sizeof(p1_bin), "%s/bin", p1_stage);
    (void)snprintf(p1_lib, sizeof(p1_lib), "%s/lib", p1_stage);
    mk_dir(p1_stage);
    mk_dir(p1_bin);
    mk_dir(p1_lib);
    (void)snprintf(file_p, sizeof(file_p), "%s/libtool", p1_bin);
    write_text_file(file_p, "libdemo v1\n", 0755);
    (void)snprintf(file_p, sizeof(file_p), "%s/only_v1", p1_bin);
    write_text_file(file_p, "old\n", 0644);
    (void)snprintf(file_p, sizeof(file_p), "%s/libdemo.so.1", p1_lib);
    write_text_file(file_p, "ELF-v1", 0755);
    (void)snprintf(link_p, sizeof(link_p), "%s/libdemo.so", p1_lib);
    assert(symlink("libdemo.so.1", link_p) == 0);

    (void)snprintf(tgz_lib1, sizeof(tgz_lib1), "%s/libdemo-1.0.tgz", root);
    struct pkg_create_spec sp_lib1 = {
        .full_name = "libdemo-1.0",
        .comment = "Demo shared library v1",
        .desc = "Demo library version 1.0",
        .prefix = cfg.prefix,
        .stage_dir = p1_stage,
    };
    assert(pkg_create(&sp_lib1, tgz_lib1, stderr) == PKG_OK);

    /* Stage libdemo-2.0 (drops only_v1, updates libtool & symlink target). */
    (void)snprintf(p2_stage, sizeof(p2_stage), "%s/st_lib2", root);
    (void)snprintf(p2_bin, sizeof(p2_bin), "%s/bin", p2_stage);
    mk_dir(p2_stage);
    mk_dir(p2_bin);
    (void)snprintf(file_p, sizeof(file_p), "%s/libtool", p2_bin);
    write_text_file(file_p, "libdemo v2\n", 0755);
    (void)snprintf(tgz_lib2, sizeof(tgz_lib2), "%s/libdemo-2.0.tgz", root);
    struct pkg_create_spec sp_lib2 = {
        .full_name = "libdemo-2.0",
        .comment = "Demo shared library v2",
        .desc = "Demo library version 2.0",
        .prefix = cfg.prefix,
        .stage_dir = p2_stage,
    };
    assert(pkg_create(&sp_lib2, tgz_lib2, stderr) == PKG_OK);

    /* Stage appdemo-1.0 depending on libdemo>=1.0. */
    (void)snprintf(app_stage, sizeof(app_stage), "%s/st_app", root);
    (void)snprintf(app_bin, sizeof(app_bin), "%s/bin", app_stage);
    mk_dir(app_stage);
    mk_dir(app_bin);
    (void)snprintf(file_p, sizeof(file_p), "%s/appdemo", app_bin);
    write_text_file(file_p, "app v1\n", 0755);
    (void)snprintf(tgz_app, sizeof(tgz_app), "%s/appdemo-1.0.tgz", root);
    const char *app_deps[] = {"libdemo>=1.0"};
    struct pkg_create_spec sp_app = {
        .full_name = "appdemo-1.0",
        .comment = "Demo application",
        .prefix = cfg.prefix,
        .stage_dir = app_stage,
        .deps = app_deps,
        .dep_count = 1U,
    };
    assert(pkg_create(&sp_app, tgz_app, stderr) == PKG_OK);

    /* Stage conflictpkg-1.0 conflicting with appdemo-*. */
    (void)snprintf(cfl_stage, sizeof(cfl_stage), "%s/st_cfl", root);
    (void)snprintf(cfl_bin, sizeof(cfl_bin), "%s/bin", cfl_stage);
    mk_dir(cfl_stage);
    mk_dir(cfl_bin);
    (void)snprintf(file_p, sizeof(file_p), "%s/cfl", cfl_bin);
    write_text_file(file_p, "cfl\n", 0755);
    (void)snprintf(tgz_cfl, sizeof(tgz_cfl), "%s/conflictpkg-1.0.tgz", root);
    const char *cfls[] = {"appdemo-*"};
    struct pkg_create_spec sp_cfl = {
        .full_name = "conflictpkg-1.0",
        .comment = "Conflicting package",
        .prefix = cfg.prefix,
        .stage_dir = cfl_stage,
        .conflicts = cfls,
        .conflict_count = 1U,
    };
    assert(pkg_create(&sp_cfl, tgz_cfl, stderr) == PKG_OK);

    /* appdemo fails without libdemo installed. */
    assert(pkg_add(&cfg, tgz_app, false, false, false, NULL) == PKG_ERR_DEPEND);

    /* Install libdemo-1.0 then appdemo-1.0. */
    assert(pkg_add(&cfg, tgz_lib1, false, false, false, stderr) == PKG_OK);
    assert(pkg_add(&cfg, tgz_lib1, false, false, false, NULL) == PKG_ERR_EXIST);
    assert(pkg_add(&cfg, tgz_app, false, false, false, stderr) == PKG_OK);

    /* Conflict package is rejected cleanly. */
    assert(pkg_add(&cfg, tgz_cfl, false, false, false, NULL) == PKG_ERR_CONFLICT);

    /* Unowned file collision is rejected with zero partial installation. */
    char col_stage[PKG_PATH_MAX];
    char col_bin[PKG_PATH_MAX];
    char tgz_col[PKG_PATH_MAX];
    (void)snprintf(col_stage, sizeof(col_stage), "%s/st_col", root);
    (void)snprintf(col_bin, sizeof(col_bin), "%s/bin", col_stage);
    mk_dir(col_stage);
    mk_dir(col_bin);
    (void)snprintf(file_p, sizeof(file_p), "%s/a_first", col_bin);
    write_text_file(file_p, "first\n", 0755);
    (void)snprintf(file_p, sizeof(file_p), "%s/z_clash", col_bin);
    write_text_file(file_p, "clash\n", 0755);
    (void)snprintf(tgz_col, sizeof(tgz_col), "%s/colpkg-1.0.tgz", root);
    struct pkg_create_spec sp_col = {
        .full_name = "colpkg-1.0",
        .comment = "Collision test package",
        .prefix = cfg.prefix,
        .stage_dir = col_stage,
    };
    assert(pkg_create(&sp_col, tgz_col, stderr) == PKG_OK);
    (void)snprintf(file_p, sizeof(file_p), "%s/bin/z_clash", cfg.prefix);
    write_text_file(file_p, "existing\n", 0644);
    assert(pkg_add(&cfg, tgz_col, false, false, false, NULL) == PKG_ERR_EXIST);
    struct stat st_col;
    (void)snprintf(file_p, sizeof(file_p), "%s/bin/a_first", cfg.prefix);
    assert(lstat(file_p, &st_col) != 0);
    (void)snprintf(file_p, sizeof(file_p), "%s/bin/z_clash", cfg.prefix);
    assert(unlink(file_p) == 0);

    /* Tight reverse dependency blocks breaking upgrade of libdemo-1.0 -> 2.0. */
    char tight_stage[PKG_PATH_MAX];
    char tight_bin[PKG_PATH_MAX];
    char tgz_tight[PKG_PATH_MAX];
    (void)snprintf(tight_stage, sizeof(tight_stage), "%s/st_tight", root);
    (void)snprintf(tight_bin, sizeof(tight_bin), "%s/bin", tight_stage);
    mk_dir(tight_stage);
    mk_dir(tight_bin);
    (void)snprintf(file_p, sizeof(file_p), "%s/tight", tight_bin);
    write_text_file(file_p, "tight\n", 0755);
    (void)snprintf(tgz_tight, sizeof(tgz_tight), "%s/tight-1.0.tgz", root);
    const char *tight_deps[] = {"libdemo<2.0"};
    struct pkg_create_spec sp_tight = {
        .full_name = "tight-1.0",
        .comment = "Tight dep package",
        .prefix = cfg.prefix,
        .stage_dir = tight_stage,
        .deps = tight_deps,
        .dep_count = 1U,
    };
    assert(pkg_create(&sp_tight, tgz_tight, stderr) == PKG_OK);
    assert(pkg_add(&cfg, tgz_tight, false, false, false, stderr) == PKG_OK);
    assert(pkg_add(&cfg, tgz_lib2, true, false, false, NULL) == PKG_ERR_DEPEND);
    assert(pkg_delete(&cfg, "tight", false, stderr) == PKG_OK);

    /* Deleting libdemo while required by appdemo is rejected. */
    assert(pkg_delete(&cfg, "libdemo", false, NULL) == PKG_ERR_REQUIRED);

    /* pkg_admin check passes on clean install. */
    size_t checked = 0U;
    size_t errs = 0U;
    assert(pkg_admin_check(&cfg, NULL, &checked, &errs, stderr) == PKG_OK);
    assert(checked == 5U && errs == 0U);

    /* Tampering with an installed file is caught by pkg_admin check. */
    (void)snprintf(file_p, sizeof(file_p), "%s/bin/libtool", cfg.prefix);
    write_text_file(file_p, "TAMPERED\n", 0755);
    assert(pkg_admin_check(&cfg, "libdemo", &checked, &errs, NULL) == PKG_ERR_HASH);
    assert(errs == 1U);

    /* Upgrade libdemo-1.0 -> libdemo-2.0 preserves +REQUIRED_BY and removes obsolete files. */
    assert(pkg_add(&cfg, tgz_lib2, true, false, false, stderr) == PKG_OK);
    /* Same-version reinstall via -u also succeeds and preserves +REQUIRED_BY. */
    assert(pkg_add(&cfg, tgz_lib2, true, false, false, stderr) == PKG_OK);
    read_text_file(file_p, buf, sizeof(buf));
    assert(strcmp(buf, "libdemo v2\n") == 0);
    struct stat st;
    (void)snprintf(file_p, sizeof(file_p), "%s/bin/only_v1", cfg.prefix);
    assert(lstat(file_p, &st) != 0);
    assert(pkg_admin_check(&cfg, NULL, &checked, &errs, stderr) == PKG_OK);
    assert(checked == 2U && errs == 0U);

    /* +REQUIRED_BY still protects libdemo-2.0 until appdemo-1.0 is deleted. */
    assert(pkg_delete(&cfg, "libdemo", false, NULL) == PKG_ERR_REQUIRED);
    assert(pkg_delete(&cfg, "appdemo", false, stderr) == PKG_OK);
    assert(pkg_delete(&cfg, "libdemo", false, stderr) == PKG_OK);

    char names[PKG_DB_MAX][PKG_NAME_MAX];
    size_t count = 99U;
    assert(pkg_db_list(&cfg, names, &count) == PKG_OK);
    assert(count == 0U);

    /* Mid-upgrade commit failure must restore backed-up files even if subdirectories were pruned. */
    char sub1_st[PKG_PATH_MAX], sub1_sh[PKG_PATH_MAX], sub1_d[PKG_PATH_MAX];
    char sub2_st[PKG_PATH_MAX], sub2_sh[PKG_PATH_MAX], sub2_d1[PKG_PATH_MAX], sub2_d2[PKG_PATH_MAX];
    char tgz_sub1[PKG_PATH_MAX], tgz_sub2[PKG_PATH_MAX];
    (void)snprintf(sub1_st, sizeof(sub1_st), "%s/st_sub1", root);
    (void)snprintf(sub1_sh, sizeof(sub1_sh), "%s/share", sub1_st);
    (void)snprintf(sub1_d, sizeof(sub1_d), "%s/subpkg", sub1_sh);
    mk_dir(sub1_st); mk_dir(sub1_sh); mk_dir(sub1_d);
    (void)snprintf(file_p, sizeof(file_p), "%s/a.txt", sub1_d);
    write_text_file(file_p, "old-a\n", 0644);
    (void)snprintf(tgz_sub1, sizeof(tgz_sub1), "%s/subpkg-1.0.tgz", root);
    struct pkg_create_spec sp_sub1 = {
        .full_name = "subpkg-1.0",
        .comment = "Subdir rollback v1",
        .prefix = cfg.prefix,
        .stage_dir = sub1_st,
    };
    assert(pkg_create(&sp_sub1, tgz_sub1, stderr) == PKG_OK);
    assert(pkg_add(&cfg, tgz_sub1, false, false, false, stderr) == PKG_OK);

    /* subpkg-2.0 updates share/subpkg/a.txt FIRST, then tries share/zblocked/x.txt where zblocked is a regular file. */
    (void)snprintf(sub2_st, sizeof(sub2_st), "%s/st_sub2", root);
    (void)snprintf(sub2_sh, sizeof(sub2_sh), "%s/share", sub2_st);
    (void)snprintf(sub2_d1, sizeof(sub2_d1), "%s/subpkg", sub2_sh);
    (void)snprintf(sub2_d2, sizeof(sub2_d2), "%s/zblocked", sub2_sh);
    mk_dir(sub2_st); mk_dir(sub2_sh); mk_dir(sub2_d1); mk_dir(sub2_d2);
    (void)snprintf(file_p, sizeof(file_p), "%s/a.txt", sub2_d1);
    write_text_file(file_p, "new-a\n", 0644);
    (void)snprintf(file_p, sizeof(file_p), "%s/x.txt", sub2_d2);
    write_text_file(file_p, "new-x\n", 0644);
    (void)snprintf(tgz_sub2, sizeof(tgz_sub2), "%s/subpkg-2.0.tgz", root);
    struct pkg_create_spec sp_sub2 = {
        .full_name = "subpkg-2.0",
        .comment = "Subdir rollback v2",
        .prefix = cfg.prefix,
        .stage_dir = sub2_st,
    };
    assert(pkg_create(&sp_sub2, tgz_sub2, stderr) == PKG_OK);
    (void)snprintf(file_p, sizeof(file_p), "%s/share/zblocked", cfg.prefix);
    write_text_file(file_p, "blocker\n", 0644);
    assert(pkg_add(&cfg, tgz_sub2, true, false, false, NULL) == PKG_ERR_ARCHIVE);
    /* v1 file under pruned share/subpkg/ must be recreated and pass pkg_admin check! */
    assert(pkg_admin_check(&cfg, "subpkg", &checked, &errs, stderr) == PKG_OK);
    assert(checked == 1U && errs == 0U);
    (void)snprintf(file_p, sizeof(file_p), "%s/share/subpkg/a.txt", cfg.prefix);
    read_text_file(file_p, buf, sizeof(buf));
    assert(strcmp(buf, "old-a\n") == 0);
    (void)snprintf(file_p, sizeof(file_p), "%s/share/zblocked", cfg.prefix);
    assert(unlink(file_p) == 0);
    assert(pkg_delete(&cfg, "subpkg", false, stderr) == PKG_OK);
}

static void test_adversarial_archives(const char *root)
{
    struct pkg_config cfg;
    char tgz[PKG_PATH_MAX];
    struct pkg_sha256_ctx sctx;
    uint8_t dig[32];
    char good_hex[PKG_HASH_HEX_LEN + 1];
    char contents[512];

    pkg_config_init_default(&cfg);
    cfg.enforce_root = false;
    (void)snprintf(cfg.db_dir, sizeof(cfg.db_dir), "%s/adv_db", root);
    (void)snprintf(cfg.prefix, sizeof(cfg.prefix), "%s/adv_pkg", root);

    pkg_sha256_init(&sctx);
    pkg_sha256_update(&sctx, "hello", 5U);
    pkg_sha256_final(&sctx, dig);
    pkg_sha256_to_hex(dig, good_hex);

    /* 1. Path traversal archive (../../etc/evil). */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_trav.tgz", root);
    gzFile gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name evil-1.0\n@cwd %s\nbin/ok\n@comment SHA256:%s\n",
                   cfg.prefix, good_hex);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "../../etc/evil", '0', 0644, "pwn", NULL);
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_ARCHIVE);

    /* 2. Symlink escape archive (bin/s -> ../../etc/passwd). */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_sym.tgz", root);
    gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name symevil-1.0\n@cwd %s\nbin/s\n@comment SYMLINK:../../etc/passwd\n",
                   cfg.prefix);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "bin/s", '2', 0777, NULL, "../../etc/passwd");
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_ARCHIVE);

    /* 3. Setuid bit rejected. */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_suid.tgz", root);
    gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name suidevil-1.0\n@cwd %s\nbin/x\n@comment SHA256:%s\n",
                   cfg.prefix, good_hex);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "bin/x", '0', 04755, "hello", NULL);
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_ARCHIVE);

    /* 4. Payload SHA-256 mismatch vs +CONTENTS. */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_hash.tgz", root);
    gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name hashevil-1.0\n@cwd %s\nbin/x\n@comment SHA256:%s\n",
                   cfg.prefix, good_hex);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "bin/x", '0', 0755, "TAMPER", NULL);
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_HASH);

    /* 5. Undeclared extra file in archive. */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_extra.tgz", root);
    gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name extrae-1.0\n@cwd %s\nbin/x\n@comment SHA256:%s\n",
                   cfg.prefix, good_hex);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "bin/x", '0', 0755, "hello", NULL);
    write_raw_ustar_entry(gz, "bin/sneaky", '0', 0755, "sneak", NULL);
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_ARCHIVE);

    /* 6. Corrupted gzip trailer CRC32 caught by draining to EOF. */
    (void)snprintf(tgz, sizeof(tgz), "%s/adv_crc.tgz", root);
    gz = gzopen(tgz, "wb");
    assert(gz != NULL);
    (void)snprintf(contents, sizeof(contents),
                   "@name crcevil-1.0\n@cwd %s\nbin/x\n@comment SHA256:%s\n",
                   cfg.prefix, good_hex);
    write_raw_ustar_entry(gz, "+CONTENTS", '0', 0644, contents, NULL);
    write_raw_ustar_entry(gz, "bin/x", '0', 0755, "hello", NULL);
    write_ustar_eof(gz);
    assert(gzclose(gz) == Z_OK);
    int fd = open(tgz, O_RDWR);
    assert(fd >= 0);
    off_t end = lseek(fd, -6, SEEK_END);
    assert(end > 0);
    uint8_t b = 0U;
    assert(read(fd, &b, 1U) == 1);
    b ^= 0xffU;
    assert(lseek(fd, end, SEEK_SET) == end);
    assert(write(fd, &b, 1U) == 1);
    assert(close(fd) == 0);
    assert(pkg_add(&cfg, tgz, false, false, false, NULL) == PKG_ERR_ARCHIVE);

    /* Confirm zero packages were committed to adv_db. */
    char names[PKG_DB_MAX][PKG_NAME_MAX];
    size_t count = 99U;
    assert(pkg_db_list(&cfg, names, &count) == PKG_OK);
    assert(count == 0U);
}

static void make_simple_pkg(
    const char *stage_root,
    const char *prefix,
    const char *full_name,
    const char *rel_bin_name,
    const char *content,
    const char *const *deps,
    size_t dep_count,
    const char *out_tgz
)
{
    char st_dir[PKG_PATH_MAX];
    char bin_dir[PKG_PATH_MAX];
    char fpath[PKG_PATH_MAX];

    (void)snprintf(st_dir, sizeof(st_dir), "%s/st_%s", stage_root, full_name);
    (void)snprintf(bin_dir, sizeof(bin_dir), "%s/bin", st_dir);
    mk_dir(st_dir);
    mk_dir(bin_dir);
    (void)snprintf(fpath, sizeof(fpath), "%s/%s", bin_dir, rel_bin_name);
    write_text_file(fpath, content, 0755);

    struct pkg_create_spec sp = {
        .full_name = full_name,
        .comment = full_name,
        .prefix = prefix,
        .stage_dir = st_dir,
        .deps = deps,
        .dep_count = dep_count,
    };
    assert(pkg_create(&sp, out_tgz, stderr) == PKG_OK);
}

static void test_pkgin_solver_upgrade_and_autoremove(const char *root)
{
    struct pkg_config cfg;
    char repo_dir[PKG_PATH_MAX];
    char repo_url[PKG_LINE_MAX];
    char tgz[PKG_PATH_MAX];
    char sha_base1[PKG_HASH_HEX_LEN + 1];
    char sha_base2[PKG_HASH_HEX_LEN + 1];
    char sha_mid1[PKG_HASH_HEX_LEN + 1];
    char sha_extra1[PKG_HASH_HEX_LEN + 1];
    char sha_app1[PKG_HASH_HEX_LEN + 1];
    char sha_app2[PKG_HASH_HEX_LEN + 1];
    char sha_manual[PKG_HASH_HEX_LEN + 1];
    char summary[4096];
    char sum_gz[PKG_PATH_MAX];

    pkg_config_init_default(&cfg);
    cfg.enforce_root = false;
    (void)snprintf(cfg.db_dir, sizeof(cfg.db_dir), "%s/pin_db", root);
    (void)snprintf(cfg.prefix, sizeof(cfg.prefix), "%s/pin_pkg", root);
    (void)snprintf(cfg.pkgin_dir, sizeof(cfg.pkgin_dir), "%s/pin_meta", root);
    (void)snprintf(repo_dir, sizeof(repo_dir), "%s/repo", root);
    (void)snprintf(repo_url, sizeof(repo_url), "file://%s", repo_dir);
    mk_dir(repo_dir);

    /* Build v1 packages: base-1.0 <- mid-1.0 <- top-1.0, plus manual-1.0. */
    (void)snprintf(tgz, sizeof(tgz), "%s/base-1.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "base-1.0", "base", "b1\n", NULL, 0U, tgz);
    assert(pkg_sha256_file(tgz, sha_base1) == PKG_OK);

    const char *d_mid[] = {"base>=1.0"};
    (void)snprintf(tgz, sizeof(tgz), "%s/mid-1.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "mid-1.0", "mid", "m1\n", d_mid, 1U, tgz);
    assert(pkg_sha256_file(tgz, sha_mid1) == PKG_OK);

    const char *d_top1[] = {"mid>=1.0"};
    (void)snprintf(tgz, sizeof(tgz), "%s/top-1.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "top-1.0", "top", "t1\n", d_top1, 1U, tgz);
    assert(pkg_sha256_file(tgz, sha_app1) == PKG_OK);

    (void)snprintf(tgz, sizeof(tgz), "%s/manual-1.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "manual-1.0", "manual", "man\n", NULL, 0U, tgz);
    assert(pkg_sha256_file(tgz, sha_manual) == PKG_OK);

    /* Write v1 pkg_summary.gz (including cycle packages, badhash, wrongsize, and spoofed @name). */
    (void)snprintf(
        summary, sizeof(summary),
        "PKGNAME=base-1.0\nCOMMENT=Base lib\nMACHINE_ARCH=riscv64\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=mid-1.0\nCOMMENT=Mid lib\nMACHINE_ARCH=riscv64\nDEPENDS=base>=1.0\nFILE_NAME=mid-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=top-1.0\nCOMMENT=Top app\nMACHINE_ARCH=riscv64\nDEPENDS=mid>=1.0\nFILE_NAME=top-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=manual-1.0\nCOMMENT=Manual pkg\nMACHINE_ARCH=riscv64\nFILE_NAME=manual-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=badhash-1.0\nCOMMENT=Tampered\nMACHINE_ARCH=riscv64\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=0000000000000000000000000000000000000000000000000000000000000000\n\n"
        "PKGNAME=wrongsize-1.0\nCOMMENT=Wrong size\nMACHINE_ARCH=riscv64\nFILE_NAME=base-1.0.tgz\nFILE_SIZE=1\nFILE_SHA256=%s\n\n"
        "PKGNAME=spoof-1.0\nCOMMENT=Spoofed name\nMACHINE_ARCH=riscv64\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=cyca-1.0\nCOMMENT=Cycle A\nDEPENDS=cycb>=1.0\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=cycb-1.0\nCOMMENT=Cycle B\nDEPENDS=cyca>=1.0\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=%s\n\n",
        sha_base1, sha_mid1, sha_app1, sha_manual, sha_base1, sha_base1, sha_base1, sha_base1
    );
    (void)snprintf(sum_gz, sizeof(sum_gz), "%s/pkg_summary.gz", repo_dir);
    gzFile gz = gzopen(sum_gz, "wb");
    assert(gz != NULL);
    assert(gzwrite(gz, summary, (unsigned)strlen(summary)) == (int)strlen(summary));
    assert(gzclose(gz) == Z_OK);

    assert(pkgin_update(&cfg, repo_url, NULL, NULL, stderr) == PKG_OK);

    /* Tampered FILE_SHA256, wrong FILE_SIZE, spoofed @name, and dependency cycles are all rejected. */
    const char *q_bad[] = {"badhash"};
    assert(pkgin_install(&cfg, repo_url, q_bad, 1U, NULL, NULL, NULL, NULL) == PKG_ERR_HASH);
    const char *q_wsz[] = {"wrongsize"};
    assert(pkgin_install(&cfg, repo_url, q_wsz, 1U, NULL, NULL, NULL, NULL) == PKG_ERR_HASH);
    const char *q_spoof[] = {"spoof"};
    assert(pkgin_install(&cfg, repo_url, q_spoof, 1U, NULL, NULL, NULL, NULL) == PKG_ERR_ARCHIVE);
    const char *q_cyc[] = {"cyca"};
    assert(pkgin_install(&cfg, repo_url, q_cyc, 1U, NULL, NULL, NULL, NULL) == PKG_ERR_CYCLE);

    /* Install top + manual; base-1.0 and mid-1.0 must be pulled automatically. */
    const char *q_inst[] = {"top", "manual"};
    assert(pkgin_install(&cfg, repo_url, q_inst, 2U, NULL, NULL, NULL, stderr) == PKG_OK);

    char names[PKG_DB_MAX][PKG_NAME_MAX];
    size_t count = 0U;
    assert(pkg_db_list(&cfg, names, &count) == PKG_OK);
    assert(count == 4U);

    struct pkg_manifest m;
    assert(pkg_db_load(&cfg, "base", &m, NULL, NULL) == PKG_OK);
    assert(m.automatic);
    pkg_manifest_free(&m);
    assert(pkg_db_load(&cfg, "top", &m, NULL, NULL) == PKG_OK);
    assert(!m.automatic);
    pkg_manifest_free(&m);

    /* Publish v2 repo: base-2.0, extra-1.0, and top-2.0 (requires base>=2.0, mid>=1.0, extra>=1.0). */
    (void)snprintf(tgz, sizeof(tgz), "%s/base-2.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "base-2.0", "base", "b2\n", NULL, 0U, tgz);
    assert(pkg_sha256_file(tgz, sha_base2) == PKG_OK);

    (void)snprintf(tgz, sizeof(tgz), "%s/extra-1.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "extra-1.0", "extra", "ex\n", NULL, 0U, tgz);
    assert(pkg_sha256_file(tgz, sha_extra1) == PKG_OK);

    const char *d_top2[] = {"base>=2.0", "mid>=1.0", "extra>=1.0"};
    (void)snprintf(tgz, sizeof(tgz), "%s/top-2.0.tgz", repo_dir);
    make_simple_pkg(root, cfg.prefix, "top-2.0", "top", "t2\n", d_top2, 3U, tgz);
    assert(pkg_sha256_file(tgz, sha_app2) == PKG_OK);

    (void)snprintf(
        summary, sizeof(summary),
        "PKGNAME=base-2.0\nCOMMENT=Base lib v2\nMACHINE_ARCH=riscv64\nFILE_NAME=base-2.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=mid-1.0\nCOMMENT=Mid lib\nMACHINE_ARCH=riscv64\nDEPENDS=base>=1.0\nFILE_NAME=mid-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=extra-1.0\nCOMMENT=Extra lib\nMACHINE_ARCH=riscv64\nFILE_NAME=extra-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=top-2.0\nCOMMENT=Top app v2\nMACHINE_ARCH=riscv64\nDEPENDS=base>=2.0\nDEPENDS=mid>=1.0\nDEPENDS=extra>=1.0\nFILE_NAME=top-2.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=manual-1.0\nCOMMENT=Manual pkg\nMACHINE_ARCH=riscv64\nFILE_NAME=manual-1.0.tgz\nFILE_SHA256=%s\n\n",
        sha_base2, sha_mid1, sha_extra1, sha_app2, sha_manual
    );
    gz = gzopen(sum_gz, "wb");
    assert(gz != NULL);
    assert(gzwrite(gz, summary, (unsigned)strlen(summary)) == (int)strlen(summary));
    assert(gzclose(gz) == Z_OK);

    assert(pkgin_update(&cfg, repo_url, NULL, NULL, stderr) == PKG_OK);

    /* Explicit upgrade of non-installed package fails with PKG_ERR_NOENT. */
    const char *q_missing[] = {"nosuchpkg"};
    assert(pkgin_upgrade(&cfg, repo_url, q_missing, 1U, NULL, NULL, NULL, NULL) == PKG_ERR_NOENT);

    assert(pkgin_upgrade(&cfg, repo_url, NULL, 0U, NULL, NULL, NULL, stderr) == PKG_OK);

    /* Installing conflicting duplicate base_names in a single transaction fails cleanly before install. */
    (void)snprintf(
        summary, sizeof(summary),
        "PKGNAME=dup-1.0\nCOMMENT=Dup 1\nFILE_NAME=base-1.0.tgz\nFILE_SHA256=%s\n\n"
        "PKGNAME=dup-2.0\nCOMMENT=Dup 2\nFILE_NAME=base-2.0.tgz\nFILE_SHA256=%s\n\n",
        sha_base1, sha_base2
    );
    gz = gzopen(sum_gz, "wb");
    assert(gz != NULL);
    assert(gzwrite(gz, summary, (unsigned)strlen(summary)) == (int)strlen(summary));
    assert(gzclose(gz) == Z_OK);
    assert(pkgin_update(&cfg, repo_url, NULL, NULL, stderr) == PKG_OK);
    const char *q_dup[] = {"dup-1.0", "dup-2.0"};
    assert(pkgin_install(&cfg, repo_url, q_dup, 2U, NULL, NULL, NULL, NULL) == PKG_ERR_CONFLICT);

    assert(pkg_db_load(&cfg, "base", &m, NULL, NULL) == PKG_OK);
    assert(strcmp(m.version, "2.0") == 0 && m.automatic);
    pkg_manifest_free(&m);
    assert(pkg_db_load(&cfg, "top", &m, NULL, NULL) == PKG_OK);
    assert(strcmp(m.version, "2.0") == 0 && !m.automatic);
    pkg_manifest_free(&m);
    assert(pkg_db_load(&cfg, "extra", &m, NULL, NULL) == PKG_OK);
    assert(m.automatic);
    pkg_manifest_free(&m);

    size_t checked = 0U, errs = 0U;
    assert(pkg_admin_check(&cfg, NULL, &checked, &errs, stderr) == PKG_OK);
    assert(checked == 5U && errs == 0U);

    /* Removing top leaves mid, base, and extra as automatic orphans; autoremove cleans all 3, keeping manual-1.0. */
    const char *q_rm[] = {"top"};
    assert(pkgin_remove(&cfg, q_rm, 1U, false, NULL, stderr) == PKG_OK);
    size_t auto_removed = 0U;
    assert(pkgin_autoremove(&cfg, &auto_removed, NULL, stderr) == PKG_OK);
    assert(auto_removed == 3U);

    assert(pkg_db_list(&cfg, names, &count) == PKG_OK);
    assert(count == 1U && strcmp(names[0], "manual-1.0") == 0);
}

static int run_cli_capture(const char *cli_path, char *const argv[], char *out_buf, size_t out_cap)
{
    int pfd[2];
    assert(pipe(pfd) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        (void)close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDERR_FILENO);
            (void)close(dn);
        }
        (void)close(pfd[1]);
        (void)execv(cli_path, argv);
        _exit(127);
    }
    (void)close(pfd[1]);
    size_t len = 0U;
    if (out_buf != NULL && out_cap > 0U) {
        for (;;) {
            if (len + 1U >= out_cap) {
                break;
            }
            ssize_t n = read(pfd[0], out_buf + len, out_cap - 1U - len);
            if (n <= 0) {
                break;
            }
            len += (size_t)n;
        }
        out_buf[len] = '\0';
    }
    (void)close(pfd[0]);
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void test_pkg_cli_binary(const char *cli_path, const char *root)
{
    char st_dir[PKG_PATH_MAX], bin_dir[PKG_PATH_MAX], fpath[PKG_PATH_MAX];
    char tgz[PKG_PATH_MAX], db_dir[PKG_PATH_MAX], pfx_dir[PKG_PATH_MAX];
    char out[1024];

    (void)snprintf(st_dir, sizeof(st_dir), "%s/cli_st", root);
    (void)snprintf(bin_dir, sizeof(bin_dir), "%s/bin", st_dir);
    (void)snprintf(fpath, sizeof(fpath), "%s/hello", bin_dir);
    (void)snprintf(tgz, sizeof(tgz), "%s/clidemo-1.0.tgz", root);
    (void)snprintf(db_dir, sizeof(db_dir), "%s/cli_db", root);
    (void)snprintf(pfx_dir, sizeof(pfx_dir), "%s/cli_pfx", root);
    mk_dir(st_dir);
    mk_dir(bin_dir);
    write_text_file(fpath, "#!/bin/sh\necho hi\n", 0755);

    /* pkg_create + pkg_info -X */
    char *av_cr[] = {
        "pkg", "pkg_create", "-n", "clidemo-1.0", "-c", "CLI test",
        "-p", "/usr/pkg", "-s", st_dir, tgz, NULL,
    };
    assert(run_cli_capture(cli_path, av_cr, out, sizeof(out)) == 0);

    char *av_x[] = {"pkg", "pkg_info", "-X", tgz, NULL};
    assert(run_cli_capture(cli_path, av_x, out, sizeof(out)) == 0);
    assert(strstr(out, "PKGNAME=clidemo-1.0\n") != NULL);
    assert(strstr(out, "FILE_SHA256=") != NULL);

    /* Custom -K/-p works as non-root and pkg_info -p -L honors -p over @cwd /usr/pkg. */
    char *av_add[] = {"pkg", "pkg_add", "-K", db_dir, "-p", pfx_dir, tgz, NULL};
    assert(run_cli_capture(cli_path, av_add, out, sizeof(out)) == 0);

    char *av_l[] = {"pkg", "pkg_info", "-K", db_dir, "-p", pfx_dir, "-q", "-L", "clidemo", NULL};
    assert(run_cli_capture(cli_path, av_l, out, sizeof(out)) == 0);
    char expected_path[PKG_PATH_MAX + 16];
    (void)snprintf(expected_path, sizeof(expected_path), "%s/bin/hello\n", pfx_dir);
    assert(strcmp(out, expected_path) == 0);

    char *av_chk[] = {"pkg", "pkg_admin", "-K", db_dir, "-p", pfx_dir, "check", NULL};
    assert(run_cli_capture(cli_path, av_chk, out, sizeof(out)) == 0);
    assert(strstr(out, "Checked 1 files, 0 errors.") != NULL);

    char *av_del[] = {"pkg", "pkg_delete", "-K", db_dir, "-p", pfx_dir, "clidemo", NULL};
    assert(run_cli_capture(cli_path, av_del, out, sizeof(out)) == 0);

    /* Invalid relative -K path fails with exit 2. */
    char *av_rel[] = {"pkg", "pkg_add", "-K", "relative/db", "-p", pfx_dir, tgz, NULL};
    assert(run_cli_capture(cli_path, av_rel, out, sizeof(out)) == 2);

    /* Double-slash //var/db/pkg cannot bypass root enforcement when running non-root. */
    if (geteuid() != 0) {
        char *av_bypass[] = {"pkg", "pkg_add", "-K", "//var/db/pkg", "-p", "//usr/pkg", tgz, NULL};
        assert(run_cli_capture(cli_path, av_bypass, out, sizeof(out)) == 1);
    }
}

int main(int argc, char **argv)
{
    const char *tmp_base = getenv("TMPDIR");
    char tmpl[PKG_PATH_MAX];
    if (tmp_base == NULL || tmp_base[0] == '\0') {
        tmp_base = "/tmp";
    }
    (void)snprintf(tmpl, sizeof(tmpl), "%s/micros-pkg-test-XXXXXX", tmp_base);
    char *root = mkdtemp(tmpl);
    assert(root != NULL);

    test_sha256_vectors();
    test_names_versions_and_paths();
    test_create_add_check_upgrade_delete(root);
    test_adversarial_archives(root);
    test_pkgin_solver_upgrade_and_autoremove(root);
    if (argc > 1 && argv[1] != NULL && argv[1][0] != '\0') {
        test_pkg_cli_binary(argv[1], root);
    }

    pkg_rm_rf(root);
    return 0;
}
