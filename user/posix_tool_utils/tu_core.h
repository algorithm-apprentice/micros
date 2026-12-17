#ifndef MICROS_POSIX_TOOL_UTILS_CORE_H
#define MICROS_POSIX_TOOL_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define TU_AR_MAGIC "!<arch>\n"
#define TU_AR_MAGIC_LEN 8U
#define TU_AR_HDR_LEN 60U
#define TU_C17O_MAGIC UINT32_C(0x4F373143)
#define TU_C17O_VERSION UINT32_C(1)

struct tu_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
};

struct tu_sym {
    char *name;
    uint64_t value;
    uint64_t size;
    char type_ch; /* T/t/D/d/B/b/R/r/U/? */
    bool is_global;
    bool is_undef;
};

struct tu_ar_member {
    char *name;
    uint64_t mtime;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;
    uint8_t *data;
    size_t size;
};

struct tu_ar {
    struct tu_ar_member *members;
    size_t count;
    size_t cap;
    bool has_symtab;
};

uint16_t tu_r16(const uint8_t *p);
uint32_t tu_r32(const uint8_t *p);
uint64_t tu_r64(const uint8_t *p);
void tu_w16(uint8_t *p, uint16_t v);
void tu_w32(uint8_t *p, uint32_t v);
void tu_w64(uint8_t *p, uint64_t v);
void tu_w32_be(uint8_t *p, uint32_t v);

bool tu_buf_reserve(struct tu_buf *b, size_t extra);
bool tu_buf_append(struct tu_buf *b, const void *src, size_t n);
bool tu_buf_putc(struct tu_buf *b, uint8_t ch);
void tu_buf_free(struct tu_buf *b);

uint8_t *tu_read_fd(int fd, size_t *size_out);
uint8_t *tu_read_file(const char *path, size_t *size_out);
bool tu_write_fd(int fd, const uint8_t *data, size_t len);
bool tu_write_file_atomic(const char *path, const uint8_t *data, size_t len, uint32_t mode);

void tu_syms_free(struct tu_sym *syms, size_t count);
bool tu_collect_obj_symbols(
    const uint8_t *data,
    size_t len,
    struct tu_sym **out_syms,
    size_t *out_count,
    bool *out_recognized
);

void tu_ar_free(struct tu_ar *ar);
bool tu_ar_parse(const uint8_t *data, size_t len, struct tu_ar *out);
bool tu_ar_serialize(const struct tu_ar *ar, bool with_symtab, struct tu_buf *out);

int tu_cmd_ar(int argc, char **argv);
int tu_cmd_nm(int argc, char **argv);
int tu_cmd_strings(int argc, char **argv);
int tu_cmd_strip(int argc, char **argv);

uint32_t tu_crc32(const uint8_t *data, size_t len);
bool tu_deflate_compress(const uint8_t *in, size_t in_len, int level, struct tu_buf *out);
bool tu_deflate_decompress(
    const uint8_t *in,
    size_t in_len,
    size_t *in_consumed_out,
    struct tu_buf *out,
    size_t max_out
);
bool tu_gzip_compress(
    const uint8_t *in,
    size_t in_len,
    int level,
    const char *orig_name,
    uint32_t mtime,
    struct tu_buf *out
);
bool tu_gzip_decompress(
    const uint8_t *in,
    size_t in_len,
    struct tu_buf *out,
    size_t max_out,
    char *err_buf,
    size_t err_cap
);

int tu_cmd_gzip(int argc, char **argv);
int tu_cmd_gunzip(int argc, char **argv);
int tu_cmd_zcat(int argc, char **argv);

struct tu_sha256_ctx {
    uint32_t state[8];
    uint64_t bit_count;
    uint8_t block[64];
    size_t block_len;
};

void tu_sha256_init(struct tu_sha256_ctx *ctx);
void tu_sha256_update(struct tu_sha256_ctx *ctx, const uint8_t *data, size_t len);
void tu_sha256_final(struct tu_sha256_ctx *ctx, uint8_t out[32]);
void tu_sha256_hex(const uint8_t digest[32], char out[65]);
int tu_cmd_sha256sum(int argc, char **argv);

bool tu_base64_encode(const uint8_t *in, size_t in_len, size_t wrap_cols, struct tu_buf *out);
bool tu_base64_decode(const uint8_t *in, size_t in_len, bool ignore_garbage, struct tu_buf *out);
int tu_cmd_base64(int argc, char **argv);

int tu_cmd_tar(int argc, char **argv);

struct sysinfo;
extern int (*tu_sysinfo_fn)(struct sysinfo *info);
extern void (*tu_sync_fn)(void);
extern int (*tu_reboot_fn)(int howto);
extern uid_t (*tu_geteuid_fn)(void);
extern unsigned int (*tu_sleep_fn)(unsigned int seconds);
extern void (*tu_shutdown_syslog_fn)(const char *msg);
extern const char *tu_rc_shutdown_path;
extern uid_t tu_rc_shutdown_expected_uid;
extern const char *tu_proc_root;

struct tm;

struct tu_syslog_rule {
    uint32_t fac_mask; /* bit (1U << fac) for fac 0..23 */
    int max_sev;       /* 0..7 inclusive, -1 for none */
    char target[256];
};

bool tu_syslog_parse_pri(
    const char *msg,
    size_t len,
    int *fac_out,
    int *sev_out,
    const char **body_out
);
bool tu_syslog_parse_conf_line(const char *line, struct tu_syslog_rule *out);
int tu_cmd_syslogd(int argc, char **argv);

struct tu_cron_entry {
    uint64_t min_mask;  /* bits 0..59 */
    uint32_t hour_mask; /* bits 0..23 */
    uint32_t dom_mask;  /* bits 1..31 */
    uint16_t mon_mask;  /* bits 1..12 */
    uint8_t dow_mask;   /* bits 0..6 (0=Sun) */
    bool dom_star;
    bool dow_star;
    bool is_reboot;
    char cmd[256];
};

bool tu_cron_parse_line(const char *line, struct tu_cron_entry *out);
bool tu_cron_match_tm(const struct tu_cron_entry *e, const struct tm *tm);
int tu_cmd_crontab(int argc, char **argv);
int tu_cmd_crond(int argc, char **argv);

extern int (*tu_chroot_fn)(const char *path);
extern int (*tu_chdir_fn)(const char *path);
extern int (*tu_setgroups_fn)(size_t size, const gid_t *list);
extern int (*tu_setgid_fn)(gid_t gid);
extern int (*tu_setuid_fn)(uid_t uid);
extern int (*tu_execvp_fn)(const char *file, char *const argv[]);
int tu_cmd_chroot(int argc, char **argv);
int tu_cmd_mkfs_mfs(int argc, char **argv);
int tu_cmd_fsck_mfs(int argc, char **argv);
int tu_cmd_mkfs_vfat(int argc, char **argv);
int tu_cmd_mkfs_ext2(int argc, char **argv);
int tu_cmd_shutdown(int argc, char **argv);

extern int (*tu_swapon_fn)(const char *path, int swapflags);
extern int (*tu_swapoff_fn)(const char *path);
extern const char *tu_proc_swaps_path;
int tu_cmd_mkswap(int argc, char **argv);
int tu_cmd_swapon(int argc, char **argv);
int tu_cmd_swapoff(int argc, char **argv);

#ifdef __riscv
#include <sys/blkdev.h>
#include <sys/cgroup.h>
#else
#define MICROS_BLKDEV_RDONLY 0x00000001U
#define MICROS_BLKDEV_MOUNTED 0x00000002U
#define MICROS_BLKDEV_ACTIVE 0x00000004U
struct micros_blkdev_status {
    uint32_t flags;
    uint32_t cipher_id;
    uint32_t sector_size;
    uint32_t reserved;
    uint64_t size_bytes;
    uint64_t data_blocks;
    uint64_t tag_blocks;
    uint64_t reads;
    uint64_t writes;
    uint64_t auth_failures;
    char name[32];
    char backing_path[128];
};
#ifndef CLONE_NEWNS
#define CLONE_NEWNS  0x00020000
#endif
#ifndef CLONE_NEWUTS
#define CLONE_NEWUTS 0x04000000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif
#ifndef CLONE_NEWNET
#define CLONE_NEWNET 0x40000000
#endif
#define CGROUP_LIMIT_PIDS_MAX   1
#define CGROUP_LIMIT_MEMORY_MAX 2
#define CGROUP_LIMIT_CPU_WEIGHT 3
#define CGROUP_NAME_MAX         32
#define CGROUP_MAX_COUNT        8
struct cgroup_stat {
    uint8_t in_use;
    uint8_t id;
    uint16_t reserved0;
    uint32_t pids_current;
    uint32_t pids_max;
    uint32_t pids_events;
    uint32_t cpu_weight;
    uint32_t oom_kills;
    uint64_t memory_current_bytes;
    uint64_t memory_max_bytes;
    uint64_t cpu_usage_ns;
    char name[CGROUP_NAME_MAX];
};
#endif

extern int (*tu_gethostname_fn)(char *name, size_t namelen);
extern int (*tu_sethostname_fn)(const char *name, size_t len);
extern int (*tu_unshare_fn)(int flags);
extern int (*tu_setns_fn)(int ns_id, int nstype);
extern const char *tu_nsenter_proc_root;
extern int (*tu_cgroup_create_fn)(const char *name);
extern int (*tu_cgroup_delete_fn)(const char *name);
extern int (*tu_cgroup_set_limit_fn)(const char *name, int kind, uint64_t value);
extern int (*tu_cgroup_attach_fn)(const char *name, pid_t pid);
extern int (*tu_cgroup_stat_fn)(struct cgroup_stat *entries, size_t max_entries);
extern int (*tu_getaffinity_mask_fn)(pid_t pid, uint64_t *mask_out);
extern int (*tu_setaffinity_mask_fn)(pid_t pid, uint64_t mask);
int tu_cmd_hostname(int argc, char **argv);
int tu_cmd_unshare(int argc, char **argv);
int tu_cmd_nsenter(int argc, char **argv);
int tu_cmd_cgctl(int argc, char **argv);
int tu_cmd_taskset(int argc, char **argv);

extern int (*tu_loop_attach_fn)(
    int loop_index, const char *backing_path, unsigned int flags, int *assigned_index_out
);
extern int (*tu_loop_detach_fn)(int loop_index);
extern int (*tu_loop_find_free_fn)(void);
extern int (*tu_loop_status_fn)(int loop_index, struct micros_blkdev_status *status_out);
extern int (*tu_crypt_open_fn)(
    const char *backing_path, const char *map_name,
    const void *passphrase, size_t passphrase_len, unsigned int flags
);
extern int (*tu_crypt_close_fn)(const char *map_name);
extern int (*tu_crypt_status_fn)(const char *map_name, struct micros_blkdev_status *status_out);
int tu_cmd_losetup(int argc, char **argv);
int tu_cmd_cryptsetup(int argc, char **argv);

void micros_mcrypt_zeroize(void *ptr, size_t len);
int micros_mcrypt_format_block(
    uint64_t backing_blocks,
    uint32_t iterations,
    const uint8_t uuid[16],
    const uint8_t master_key[32],
    const uint8_t salt[32],
    const uint8_t nonce[12],
    const uint8_t *pass,
    size_t pass_len,
    uint8_t header_block_out[4096],
    uint64_t *data_blocks_out
);
int micros_mcrypt_inspect_block(
    const uint8_t header_block[4096],
    uint32_t *version_out,
    uint32_t *sector_size_out,
    uint64_t *backing_blocks_out,
    uint64_t *tag_blocks_out,
    uint64_t *data_blocks_out,
    uint8_t uuid_out[16],
    uint32_t slot_state_out[2],
    uint32_t slot_iters_out[2]
);
int micros_mcrypt_add_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    const uint8_t *new_pass,
    size_t new_len,
    uint32_t new_iterations,
    const uint8_t new_salt[32],
    const uint8_t new_nonce[12],
    uint32_t *new_slot_out
);
int micros_mcrypt_kill_keyslot_block(
    uint8_t header_block[4096],
    const uint8_t *existing_pass,
    size_t existing_len,
    uint32_t kill_slot
);

int tu_cmd_free(int argc, char **argv);
int tu_cmd_reboot(int argc, char **argv);
int tu_cmd_poweroff(int argc, char **argv);
int tu_cmd_halt(int argc, char **argv);
int tu_cmd_top(int argc, char **argv);

#endif
