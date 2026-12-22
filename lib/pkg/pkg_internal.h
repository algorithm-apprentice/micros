#ifndef MICROS_LIB_PKG_PKG_INTERNAL_H
#define MICROS_LIB_PKG_PKG_INTERNAL_H

#include "lib/pkg/pkg_core.h"

#include <stdarg.h>

enum {
    PKG_MAX_DIR_DEPTH = 32,
};

void pkg_errf(FILE *err_out, const char *fmt, ...);
bool pkg_fmt_path(char *out, size_t cap, const char *fmt, ...);
bool pkg_is_valid_hex64(const char *s);
bool pkg_parse_abs_prefix(const char *raw, char *out, size_t cap);
const char *pkg_effective_prefix(
    const struct pkg_config *cfg,
    const struct pkg_manifest *m
);
enum pkg_error pkg_manifest_append_file(
    struct pkg_manifest *m,
    const struct pkg_file_entry *entry
);
enum pkg_error pkg_mkdirs_under(const char *root, const char *rel_dir);
enum pkg_error pkg_mkdirs_abs(const char *abs_dir);
void pkg_rm_rf(const char *path);
void pkg_prune_empty_dirs(const char *root, const char *rel_path);
enum pkg_error pkg_read_entire_file(
    const char *path,
    size_t max_bytes,
    char **buf_out,
    size_t *len_out
);
enum pkg_error pkg_write_file_atomic(
    const char *path,
    const void *data,
    size_t len,
    uint32_t mode
);
enum pkg_error pkg_copy_file_mode(const char *src, const char *dst, uint32_t mode);
enum pkg_error pkg_extract_and_verify_tgz(
    const char *tgz_path,
    const char *stage_dir,
    struct pkg_manifest *manifest_out,
    char **raw_contents_out,
    char **raw_comment_out,
    char **raw_desc_out,
    char **raw_build_info_out,
    FILE *err_out
);

#endif
