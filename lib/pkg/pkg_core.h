#ifndef MICROS_LIB_PKG_PKG_CORE_H
#define MICROS_LIB_PKG_PKG_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum {
    PKG_NAME_MAX = 128,
    PKG_PATH_MAX = 256,
    PKG_LINE_MAX = 512,
    PKG_HASH_HEX_LEN = 64,
    PKG_DEPS_MAX = 32,
    PKG_CFLS_MAX = 16,
    PKG_FILES_MAX = 256,
    PKG_DB_MAX = 128,
    PKG_REPO_MAX = 128,
    PKG_MEMBER_MAX_BYTES = 16 * 1024 * 1024,
    PKG_TOTAL_MAX_BYTES = 48 * 1024 * 1024,
};

enum pkg_error {
    PKG_OK = 0,
    PKG_ERR_INVALID = -1,
    PKG_ERR_IO = -2,
    PKG_ERR_NOENT = -3,
    PKG_ERR_EXIST = -4,
    PKG_ERR_PERM = -5,
    PKG_ERR_HASH = -6,
    PKG_ERR_ARCHIVE = -7,
    PKG_ERR_DEPEND = -8,
    PKG_ERR_CONFLICT = -9,
    PKG_ERR_REQUIRED = -10,
    PKG_ERR_CYCLE = -11,
    PKG_ERR_LIMIT = -12,
    PKG_ERR_FETCH = -13,
    PKG_ERR_NOMEM = -14,
};

struct pkg_config {
    char db_dir[PKG_PATH_MAX];
    char prefix[PKG_PATH_MAX];
    char pkgin_dir[PKG_PATH_MAX];
    bool enforce_root;
};

struct pkg_file_entry {
    char rel_path[PKG_PATH_MAX];
    char sha256[PKG_HASH_HEX_LEN + 1];
    char link_target[PKG_PATH_MAX];
    uint32_t mode;
    uint8_t kind; /* 0 = regular file, 1 = symlink */
};

struct pkg_manifest {
    char full_name[PKG_NAME_MAX];
    char base_name[PKG_NAME_MAX];
    char version[PKG_NAME_MAX];
    char cwd[PKG_PATH_MAX];
    char comment[PKG_LINE_MAX];
    char desc[PKG_LINE_MAX];
    char deps[PKG_DEPS_MAX][PKG_NAME_MAX];
    size_t dep_count;
    char conflicts[PKG_CFLS_MAX][PKG_NAME_MAX];
    size_t conflict_count;
    struct pkg_file_entry *files;
    size_t file_count;
    size_t file_cap;
    bool automatic;
};

struct pkg_summary_entry {
    char full_name[PKG_NAME_MAX];
    char base_name[PKG_NAME_MAX];
    char version[PKG_NAME_MAX];
    char comment[PKG_LINE_MAX];
    char machine_arch[32];
    char file_name[PKG_NAME_MAX];
    char file_sha256[PKG_HASH_HEX_LEN + 1];
    uint64_t file_size;
    char deps[PKG_DEPS_MAX][PKG_NAME_MAX];
    size_t dep_count;
    char conflicts[PKG_CFLS_MAX][PKG_NAME_MAX];
    size_t conflict_count;
};

struct pkg_summary_list {
    struct pkg_summary_entry *items;
    size_t count;
    size_t cap;
};

struct pkg_sha256_ctx {
    uint32_t state[8];
    uint64_t total_bits;
    uint8_t buf[64];
    size_t buf_len;
};

struct pkg_create_spec {
    const char *full_name;
    const char *comment;
    const char *desc;
    const char *prefix;
    const char *stage_dir;
    const char *const *deps;
    size_t dep_count;
    const char *const *conflicts;
    size_t conflict_count;
};

typedef int (*pkg_fetch_fn)(const char *url, const char *dest_path, void *ctx);

const char *pkg_strerror(enum pkg_error err);
void pkg_config_init_default(struct pkg_config *cfg);
void pkg_manifest_free(struct pkg_manifest *m);
void pkg_summary_free(struct pkg_summary_list *list);

/* SHA-256 primitives */
void pkg_sha256_init(struct pkg_sha256_ctx *ctx);
void pkg_sha256_update(struct pkg_sha256_ctx *ctx, const void *data, size_t len);
void pkg_sha256_final(struct pkg_sha256_ctx *ctx, uint8_t out[32]);
void pkg_sha256_to_hex(const uint8_t digest[32], char hex_out[PKG_HASH_HEX_LEN + 1]);
enum pkg_error pkg_sha256_file(const char *path, char hex_out[PKG_HASH_HEX_LEN + 1]);

/* Naming, Dewey version comparison, and safe path parsing */
bool pkg_split_name(
    const char *full_name,
    char *base_out,
    size_t base_cap,
    char *ver_out,
    size_t ver_cap
);
int pkg_dewey_cmp(const char *a, const char *b);
bool pkg_pattern_match(const char *pattern, const char *full_name);
bool pkg_parse_rel_path(const char *raw, char *out, size_t out_cap);
bool pkg_parse_symlink_target(const char *rel_link_path, const char *target);

/* Manifest (+CONTENTS) & repository (pkg_summary) parsing */
enum pkg_error pkg_manifest_parse_contents(const char *text, struct pkg_manifest *out);
enum pkg_error pkg_summary_parse(const char *text, struct pkg_summary_list *out);
enum pkg_error pkg_summary_load_file(const char *path, struct pkg_summary_list *out);

/* Core package operations */
enum pkg_error pkg_create(
    const struct pkg_create_spec *spec,
    const char *out_tgz_path,
    FILE *err_out
);
enum pkg_error pkg_add(
    const struct pkg_config *cfg,
    const char *tgz_path,
    bool upgrade,
    bool automatic,
    bool force,
    FILE *err_out
);
enum pkg_error pkg_delete(
    const struct pkg_config *cfg,
    const char *pkg_query,
    bool force,
    FILE *err_out
);
enum pkg_error pkg_db_list(
    const struct pkg_config *cfg,
    char names_out[PKG_DB_MAX][PKG_NAME_MAX],
    size_t *count_out
);
enum pkg_error pkg_db_load(
    const struct pkg_config *cfg,
    const char *pkg_query,
    struct pkg_manifest *out,
    char required_by[PKG_DB_MAX][PKG_NAME_MAX],
    size_t *req_by_count
);
enum pkg_error pkg_admin_check(
    const struct pkg_config *cfg,
    const char *pkg_query_or_null,
    size_t *checked_files_out,
    size_t *errors_out,
    FILE *err_out
);

/* High-level pkgin solver & repository operations */
enum pkg_error pkgin_update(
    const struct pkg_config *cfg,
    const char *repo_url,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *err_out
);
enum pkg_error pkgin_install(
    const struct pkg_config *cfg,
    const char *repo_url,
    const char *const *queries,
    size_t query_count,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *out,
    FILE *err_out
);
enum pkg_error pkgin_upgrade(
    const struct pkg_config *cfg,
    const char *repo_url,
    const char *const *queries_or_null,
    size_t query_count,
    pkg_fetch_fn fetch_fn,
    void *fetch_ctx,
    FILE *out,
    FILE *err_out
);
enum pkg_error pkgin_remove(
    const struct pkg_config *cfg,
    const char *const *queries,
    size_t query_count,
    bool force,
    FILE *out,
    FILE *err_out
);
enum pkg_error pkgin_autoremove(
    const struct pkg_config *cfg,
    size_t *removed_count_out,
    FILE *out,
    FILE *err_out
);

#endif
