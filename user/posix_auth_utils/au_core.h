#ifndef MICROS_POSIX_AUTH_UTILS_CORE_H
#define MICROS_POSIX_AUTH_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

enum {
    AU_NAME_MAX = 32,
    AU_PASS_MAX = 128,
    AU_HASH_MAX = 160,
    AU_MAX_GROUPS = 16,
};

struct au_pw_rec {
    char *name;
    char *passwd;
    uint32_t uid;
    uint32_t gid;
    char *gecos;
    char *dir;
    char *shell;
};

struct au_pw_tab {
    struct au_pw_rec *items;
    size_t count;
    size_t cap;
};

struct au_sp_rec {
    char *name;
    char *hash;
    char *rest; /* fields after hash, starting without leading ':' */
};

struct au_sp_tab {
    struct au_sp_rec *items;
    size_t count;
    size_t cap;
};

struct au_gr_rec {
    char *name;
    char *passwd;
    uint32_t gid;
    char *members; /* comma-separated member list */
};

struct au_gr_tab {
    struct au_gr_rec *items;
    size_t count;
    size_t cap;
};

const char *au_passwd_path(void);
const char *au_shadow_path(void);
const char *au_group_path(void);
const char *au_sudoers_path(void);
uid_t au_real_uid(void);
uid_t au_eff_uid(void);

#ifdef MICROS_HOST_TEST
void au_test_set_paths(const char *passwd_p, const char *shadow_p, const char *group_p);
void au_test_set_sudoers_path(const char *sudoers_p);
void au_test_set_uids(uid_t real_uid, uid_t eff_uid);
#endif

void au_zero_mem(void *ptr, size_t len);
bool au_ct_eq(const char *a, const char *b);
bool au_valid_name(const char *s);
bool au_valid_field(const char *s);
bool au_valid_abs_path(const char *s);
bool au_parse_u32(const char *s, uint32_t *out);

bool au_write_atomic(const char *path, const uint8_t *data, size_t len, mode_t mode);
int au_db_lock(void);
void au_db_unlock(int lock_fd);

void au_pw_free(struct au_pw_tab *t);
bool au_pw_load(struct au_pw_tab *t);
bool au_pw_save(const struct au_pw_tab *t);
struct au_pw_rec *au_pw_find_name(struct au_pw_tab *t, const char *name);
struct au_pw_rec *au_pw_find_uid(struct au_pw_tab *t, uint32_t uid);
bool au_pw_add(
    struct au_pw_tab *t,
    const char *name,
    const char *passwd,
    uint32_t uid,
    uint32_t gid,
    const char *gecos,
    const char *dir,
    const char *shell
);

void au_sp_free(struct au_sp_tab *t);
bool au_sp_load(struct au_sp_tab *t, bool allow_missing);
bool au_sp_save(const struct au_sp_tab *t);
struct au_sp_rec *au_sp_find_name(struct au_sp_tab *t, const char *name);
bool au_sp_set(struct au_sp_tab *t, const char *name, const char *hash);

void au_gr_free(struct au_gr_tab *t);
bool au_gr_load(struct au_gr_tab *t);
bool au_gr_save(const struct au_gr_tab *t);
struct au_gr_rec *au_gr_find_name(struct au_gr_tab *t, const char *name);
struct au_gr_rec *au_gr_find_gid(struct au_gr_tab *t, uint32_t gid);
bool au_gr_add(struct au_gr_tab *t, const char *name, uint32_t gid, const char *members);
bool au_gr_member_add(struct au_gr_rec *gr, const char *user);
bool au_gr_member_remove(struct au_gr_rec *gr, const char *user);
bool au_gr_has_member(const struct au_gr_rec *gr, const char *user);

bool au_hash_password(const char *plain, char *out, size_t out_cap);
bool au_verify_password(const char *user, const char *plain);
int au_read_line(int fd, char *buf, size_t cap, bool noecho, const char *prompt);
size_t au_collect_user_gids(gid_t primary, const char *username, gid_t *out, size_t cap);
bool au_drop_credentials(uid_t uid, gid_t gid, const char *username);

int au_cmd_passwd(int argc, char **argv);
int au_cmd_su(int argc, char **argv);
int au_cmd_login(int argc, char **argv);
int au_cmd_groupadd(int argc, char **argv);
int au_cmd_useradd(int argc, char **argv);
int au_cmd_userdel(int argc, char **argv);
int au_cmd_sudo(int argc, char **argv);
int au_cmd_visudo(int argc, char **argv);

#endif
