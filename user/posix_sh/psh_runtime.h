#ifndef MICROS_USER_POSIX_SH_RUNTIME_H
#define MICROS_USER_POSIX_SH_RUNTIME_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "user/posix_sh/psh_core.h"

enum {
    PSH_JOB_CAP = 16,
    PSH_REDIR_SAVE_CAP = 16,
    PSH_MAX_FUNC_DEPTH = 32,
    PSH_HIST_CAP = 64,
};

struct psh_hist_entry {
    int number;
    char *line;
};

struct psh_edit_io {
    void *ctx;
    int (*read_byte)(void *ctx, uint8_t *out);
    int (*read_chunk)(void *ctx, uint8_t *buf, size_t cap);
    int (*write_bytes)(void *ctx, const void *buf, size_t len);
};

struct psh_var {
    char *name;
    char *value; /* NULL allowed when exported/readonly before assignment */
    bool exported;
    bool readonly;
};

struct psh_func {
    char *name;
    struct psh_node *body;
};

struct psh_alias {
    char *name;
    char *value;
};

struct psh_job {
    bool active;
    int id;
    pid_t pgid;
    pid_t pid;
    bool stopped;
    bool done;
    int status;
    char *command;
};

struct psh_exec_hdoc {
    pid_t pid;
    int fd;
};

struct psh_shell {
    struct psh_var *vars;
    size_t var_count;
    size_t var_cap;

    struct psh_func *funcs;
    size_t func_count;
    size_t func_cap;

    struct psh_alias *aliases;
    size_t alias_count;
    size_t alias_cap;
    int alias_depth;
    const char *active_aliases[16];

    struct psh_job jobs[PSH_JOB_CAP];
    int next_job_id;

    struct psh_exec_hdoc exec_hdocs[PSH_REDIR_SAVE_CAP];
    size_t exec_hdoc_count;

    struct psh_hist_entry history[PSH_HIST_CAP];
    size_t hist_count;
    int hist_next_num;

    uint8_t tty_rx_buf[128];
    size_t tty_rx_pos;
    size_t tty_rx_len;

    char *traps[NSIG];
    bool in_trap;

    char *arg0;
    char **pos_argv;
    int pos_argc;

    int last_status;
    pid_t root_pid;
    pid_t last_bg_pid;
    pid_t shell_pgid;
    pid_t orig_fg_pgid;
    bool interactive;
    bool opt_errexit;
    bool opt_nounset;
    bool opt_xtrace;
    bool in_condition;

    int loop_depth;
    int func_depth;
    int dot_depth;
    int fc_depth;
    int break_count;
    int continue_count;
    long getopts_last_ind;
    size_t getopts_char_off;
    bool in_getopts;
    bool return_requested;
    int return_code;
    bool exit_requested;
    int exit_code;
};

/* Variables and functions (psh_vars.c) */
void psh_vars_init(struct psh_shell *sh);
void psh_vars_free(struct psh_shell *sh);
const char *psh_var_get(const struct psh_shell *sh, const char *name);
bool psh_var_set(struct psh_shell *sh, const char *name, const char *value, bool mark_export);
bool psh_var_unset(struct psh_shell *sh, const char *name);
bool psh_var_export(struct psh_shell *sh, const char *name);
bool psh_var_is_exported(const struct psh_shell *sh, const char *name);
void psh_var_restore(
    struct psh_shell *sh,
    const char *name,
    bool had_value,
    const char *old_value,
    bool was_exported
);
bool psh_var_readonly(struct psh_shell *sh, const char *name);
bool psh_var_is_readonly(const struct psh_shell *sh, const char *name);
bool psh_func_set(struct psh_shell *sh, const char *name, const struct psh_node *body);
const struct psh_node *psh_func_get(const struct psh_shell *sh, const char *name);
bool psh_func_unset(struct psh_shell *sh, const char *name);
bool psh_alias_set(struct psh_shell *sh, const char *name, const char *value);
const char *psh_alias_get(const struct psh_shell *sh, const char *name);
bool psh_alias_unset(struct psh_shell *sh, const char *name);
void psh_alias_clear(struct psh_shell *sh);
char **psh_vars_build_envp(
    const struct psh_shell *sh,
    char *const *extra_names,
    char *const *extra_vals,
    size_t extra_count,
    size_t max_entries
);
void psh_vars_free_envp(char **envp);
void psh_set_positional(struct psh_shell *sh, char *const *argv, int argc);

/* Jobs and traps (psh_jobs.c) */
void psh_jobs_init(struct psh_shell *sh);
void psh_jobs_free(struct psh_shell *sh);
void psh_jobs_prepare_child(struct psh_shell *sh, bool is_bg_non_interactive);
int psh_job_add(struct psh_shell *sh, pid_t pgid, pid_t pid, const char *cmd);
void psh_jobs_reap_nonblocking(struct psh_shell *sh, bool print_done);
void psh_jobs_reap_hdocs(struct psh_shell *sh, bool exiting);
int psh_job_wait_foreground(struct psh_shell *sh, pid_t pgid, pid_t last_pid, const char *cmd);
int psh_job_wait_pid(struct psh_shell *sh, pid_t target_pid);
struct psh_job *psh_job_find(struct psh_shell *sh, const char *spec);
int psh_parse_signal_spec(const char *spec);
int psh_trap_set(struct psh_shell *sh, const char *sig_spec, const char *action);
void psh_trap_run_pending(struct psh_shell *sh);
void psh_trap_run_exit(struct psh_shell *sh);
int psh_status_from_wait(int wstatus);

/* Builtins (psh_builtins.c) */
bool psh_is_special_builtin(const char *name);
bool psh_is_builtin(const char *name);
int psh_run_builtin(struct psh_shell *sh, int argc, char **argv);

/* Interactive line editing and command history (psh_edit.c) */
void psh_hist_init(struct psh_shell *sh);
void psh_hist_free(struct psh_shell *sh);
void psh_hist_clear(struct psh_shell *sh);
void psh_hist_add(struct psh_shell *sh, const char *line, bool persist);
int psh_blt_history(struct psh_shell *sh, int argc, char **argv);
int psh_blt_fc(struct psh_shell *sh, int argc, char **argv);
int psh_edit_line(
    struct psh_shell *sh,
    const char *prompt,
    char *buf,
    size_t cap,
    const struct psh_edit_io *io
);

/* Execution & I/O (psh_exec.c, psh_main.c) */
int psh_exec_node(struct psh_shell *sh, const struct psh_node *node);
int psh_eval_string(struct psh_shell *sh, const char *script);
int psh_exec_file_direct(struct psh_shell *sh, int argc, char **argv, char **envp);
int psh_exec_external_cmd(struct psh_shell *sh, int argc, char **argv, bool default_path);
char *psh_find_in_path(const struct psh_shell *sh, const char *cmd, bool default_path);
char *psh_read_fd_all(int fd);

#endif
