#ifndef MICROS_USER_POSIX_EXT_UTILS_XU_CORE_H
#define MICROS_USER_POSIX_EXT_UTILS_XU_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

struct xu_buf {
    char *data;
    size_t len;
    size_t cap;
};

void xu_buf_init(struct xu_buf *b);
void xu_buf_clear(struct xu_buf *b);
void xu_buf_free(struct xu_buf *b);
bool xu_buf_reserve(struct xu_buf *b, size_t extra);
bool xu_buf_push(struct xu_buf *b, char c);
bool xu_buf_append(struct xu_buf *b, const char *s, size_t n);
bool xu_buf_append_str(struct xu_buf *b, const char *s);

/* Read one line from fp into out (excluding trailing '\n'). Returns false on immediate EOF. */
bool xu_read_line(FILE *fp, struct xu_buf *out, bool *had_nl);

char *xu_join_path(const char *dir, const char *name);
const char *xu_basename_ptr(const char *path);
int xu_mkdir_p(const char *path, mode_t mode);

bool xu_parse_i64(const char *s, int64_t *out);
bool xu_parse_u64_base(const char *s, int base, uint64_t *out);

/*
 * Spawn argv[0] via execvp and wait for completion.
 * Sets *exec_errno_out to 0 if execvp succeeded (status in *wstatus_out),
 * or to child errno if execvp failed (ENOENT -> 127, other -> 126).
 * Returns 0 on wait completion, -1 on fork/pipe/wait failure.
 */
void xu_reset_getopt(void);

int xu_spawn_and_wait(char *const *argv, int *wstatus_out, int *exec_errno_out);

/* Specialized POSIX.1-2024 utility applets */
int xu_cmd_sed(int argc, char **argv);
int xu_cmd_awk(int argc, char **argv);
int xu_cmd_find(int argc, char **argv);
int xu_cmd_xargs(int argc, char **argv);
int xu_cmd_diff(int argc, char **argv);
int xu_cmd_pax(int argc, char **argv);

#endif
