#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    TU_BLK_BLOCK_SIZE = 4096,
    TU_BLK_KEY_BYTES = 32,
    TU_BLK_SALT_BYTES = 32,
    TU_BLK_NONCE_BYTES = 12,
    TU_BLK_UUID_BYTES = 16,
    TU_BLK_PASS_MAX = 128,
    TU_BLK_KEYSLOTS = 2,
    TU_BLK_DEFAULT_ITERS = 1024,
    TU_BLK_MAX_ITERS = 65536,
    TU_BLK_MIN_BACKING_BLOCKS = 4,
};

#ifndef __riscv
static int stub_loop_attach(int idx, const char *p, unsigned int fl, int *out)
{
    (void)idx; (void)p; (void)fl; (void)out;
    errno = ENOSYS;
    return -1;
}
static int stub_loop_detach(int idx)
{
    (void)idx;
    errno = ENOSYS;
    return -1;
}
static int stub_loop_find_free(void)
{
    errno = ENOSYS;
    return -1;
}
static int stub_loop_status(int idx, struct micros_blkdev_status *st)
{
    (void)idx; (void)st;
    errno = ENOSYS;
    return -1;
}
static int stub_crypt_open(const char *p, const char *n, const void *pw, size_t len, unsigned int fl)
{
    (void)p; (void)n; (void)pw; (void)len; (void)fl;
    errno = ENOSYS;
    return -1;
}
static int stub_crypt_close(const char *n)
{
    (void)n;
    errno = ENOSYS;
    return -1;
}
static int stub_crypt_status(const char *n, struct micros_blkdev_status *st)
{
    (void)n; (void)st;
    errno = ENOSYS;
    return -1;
}
#endif

int (*tu_loop_attach_fn)(
    int loop_index, const char *backing_path, unsigned int flags, int *assigned_index_out
) =
#ifdef __riscv
    micros_loop_attach;
#else
    stub_loop_attach;
#endif

int (*tu_loop_detach_fn)(int loop_index) =
#ifdef __riscv
    micros_loop_detach;
#else
    stub_loop_detach;
#endif

int (*tu_loop_find_free_fn)(void) =
#ifdef __riscv
    micros_loop_find_free;
#else
    stub_loop_find_free;
#endif

int (*tu_loop_status_fn)(int loop_index, struct micros_blkdev_status *status_out) =
#ifdef __riscv
    micros_loop_status;
#else
    stub_loop_status;
#endif

int (*tu_crypt_open_fn)(
    const char *backing_path, const char *map_name,
    const void *passphrase, size_t passphrase_len, unsigned int flags
) =
#ifdef __riscv
    micros_crypt_open;
#else
    stub_crypt_open;
#endif

int (*tu_crypt_close_fn)(const char *map_name) =
#ifdef __riscv
    micros_crypt_close;
#else
    stub_crypt_close;
#endif

int (*tu_crypt_status_fn)(const char *map_name, struct micros_blkdev_status *status_out) =
#ifdef __riscv
    micros_crypt_status;
#else
    stub_crypt_status;
#endif

static bool parse_loop_dev_index(const char *s, int *idx_out)
{
    if (s == NULL) {
        return false;
    }
    const char *p = s;

    if (strncmp(p, "/dev/", 5U) == 0) {
        p += 5U;
    }
    if (strncmp(p, "loop", 4U) != 0) {
        return false;
    }
    p += 4U;
    if (p[0] < '0' || p[0] > '9' || p[1] != '\0') {
        return false;
    }
    *idx_out = (int)(p[0] - '0');
    return true;
}

static bool blk_pread_exact(int fd, uint64_t off, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0U;

    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            errno = EIO;
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static bool blk_pwrite_exact(int fd, uint64_t off, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0U;

    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, (off_t)(off + done));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            errno = EIO;
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

static bool fill_random_bytes(uint8_t *out, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return false;
    }
    size_t done = 0U;

    while (done < len) {
        ssize_t n = read(fd, out + done, len - done);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return false;
        }
        if (n == 0) {
            (void)close(fd);
            return false;
        }
        done += (size_t)n;
    }
    (void)close(fd);
    return true;
}

static bool read_passphrase(
    const char *keyfile,
    uint8_t out[TU_BLK_PASS_MAX],
    size_t *len_out
)
{
    memset(out, 0, TU_BLK_PASS_MAX);
    *len_out = 0U;
    if (keyfile != NULL && strcmp(keyfile, "-") != 0) {
        int fd = open(keyfile, O_RDONLY | O_CLOEXEC);

        if (fd < 0) {
            (void)fprintf(stderr, "cryptsetup: cannot open key file '%s': %s\n",
                          keyfile, strerror(errno));
            return false;
        }
        size_t total = 0U;

        while (total < TU_BLK_PASS_MAX) {
            ssize_t n = read(fd, out + total, TU_BLK_PASS_MAX - total);

            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                (void)close(fd);
                micros_mcrypt_zeroize(out, TU_BLK_PASS_MAX);
                return false;
            }
            if (n == 0) {
                break;
            }
            total += (size_t)n;
        }
        (void)close(fd);
        if (total == 0U) {
            (void)fprintf(stderr, "cryptsetup: empty key file '%s'\n", keyfile);
            return false;
        }
        *len_out = total;
        return true;
    }

    size_t n = 0U;
    int ch;

    while ((ch = fgetc(stdin)) != EOF) {
        if (ch == '\n') {
            break;
        }
        if (n < TU_BLK_PASS_MAX) {
            out[n++] = (uint8_t)ch;
        }
    }
    if (n > 0U && out[n - 1U] == '\r') {
        out[--n] = 0U;
    }
    if (n == 0U) {
        (void)fprintf(stderr, "cryptsetup: empty passphrase\n");
        return false;
    }
    *len_out = n;
    return true;
}

static bool parse_u32_strict(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    uint64_t v = 0U;

    for (size_t i = 0U; s[i] != '\0'; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10U + (uint64_t)(s[i] - '0');
        if (v > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)v;
    return true;
}

/* ==================== /bin/losetup ==================== */

static void print_loop_status(int idx, const struct micros_blkdev_status *st)
{
    const char *rw = (st->flags & MICROS_BLKDEV_RDONLY) != 0U ? "ro" : "rw";

    (void)printf("/dev/loop%d: [%s] %llu %s\n",
                 idx, rw, (unsigned long long)st->size_bytes, st->backing_path);
}

int tu_cmd_losetup(int argc, char **argv)
{
    bool opt_find = false;
    bool opt_show = false;
    bool opt_detach = false;
    bool opt_all = false;
    bool opt_ro = false;
    int pos = 1;

    while (pos < argc && argv[pos][0] == '-' && argv[pos][1] != '\0') {
        if (strcmp(argv[pos], "--") == 0) {
            ++pos;
            break;
        }
        if (strcmp(argv[pos], "-f") == 0 || strcmp(argv[pos], "--find") == 0) {
            opt_find = true;
        } else if (strcmp(argv[pos], "--show") == 0) {
            opt_show = true;
        } else if (strcmp(argv[pos], "-d") == 0 || strcmp(argv[pos], "--detach") == 0) {
            opt_detach = true;
        } else if (strcmp(argv[pos], "-a") == 0 || strcmp(argv[pos], "--all") == 0
                   || strcmp(argv[pos], "-l") == 0) {
            opt_all = true;
        } else if (strcmp(argv[pos], "-r") == 0 || strcmp(argv[pos], "--read-only") == 0) {
            opt_ro = true;
        } else if (strcmp(argv[pos], "-h") == 0 || strcmp(argv[pos], "--help") == 0) {
            (void)printf("usage: losetup [-a] [-f [--show]] [-r] [-d /dev/loopN] [/dev/loopN file]\n");
            return 0;
        } else {
            (void)fprintf(stderr, "losetup: unknown option '%s'\n", argv[pos]);
            return 1;
        }
        ++pos;
    }

    int npos = argc - pos;

    if (opt_detach) {
        if (npos != 1) {
            (void)fprintf(stderr, "losetup: -d requires a loop device\n");
            return 1;
        }
        int idx = -1;

        if (!parse_loop_dev_index(argv[pos], &idx)) {
            (void)fprintf(stderr, "losetup: invalid loop device '%s'\n", argv[pos]);
            return 1;
        }
        if (tu_loop_detach_fn(idx) != 0) {
            (void)fprintf(stderr, "losetup: detach /dev/loop%d: %s\n", idx, strerror(errno));
            return 1;
        }
        return 0;
    }

    if (opt_find) {
        if (npos == 0) {
            int idx = tu_loop_find_free_fn();

            if (idx < 0) {
                (void)fprintf(stderr, "losetup: cannot find free loop device: %s\n", strerror(errno));
                return 1;
            }
            (void)printf("/dev/loop%d\n", idx);
            return 0;
        }
        if (npos == 1) {
            int assigned = -1;
            unsigned int fl = opt_ro ? MICROS_BLKDEV_RDONLY : 0U;

            if (tu_loop_attach_fn(-1, argv[pos], fl, &assigned) != 0) {
                (void)fprintf(stderr, "losetup: attach '%s': %s\n", argv[pos], strerror(errno));
                return 1;
            }
            if (opt_show) {
                (void)printf("/dev/loop%d\n", assigned);
            }
            return 0;
        }
        (void)fprintf(stderr, "losetup: too many operands for -f\n");
        return 1;
    }

    if (opt_all || npos == 0) {
        for (int i = 0; i < 4; ++i) {
            struct micros_blkdev_status st;

            if (tu_loop_status_fn(i, &st) == 0) {
                print_loop_status(i, &st);
            }
        }
        return 0;
    }

    if (npos == 1) {
        int idx = -1;
        struct micros_blkdev_status st;

        if (!parse_loop_dev_index(argv[pos], &idx)) {
            (void)fprintf(stderr, "losetup: invalid loop device '%s'\n", argv[pos]);
            return 1;
        }
        if (tu_loop_status_fn(idx, &st) != 0) {
            (void)fprintf(stderr, "losetup: /dev/loop%d: %s\n", idx, strerror(errno));
            return 1;
        }
        print_loop_status(idx, &st);
        return 0;
    }

    if (npos == 2) {
        int idx = -1;
        int assigned = -1;
        unsigned int fl = opt_ro ? MICROS_BLKDEV_RDONLY : 0U;

        if (!parse_loop_dev_index(argv[pos], &idx)) {
            (void)fprintf(stderr, "losetup: invalid loop device '%s'\n", argv[pos]);
            return 1;
        }
        if (tu_loop_attach_fn(idx, argv[pos + 1], fl, &assigned) != 0) {
            (void)fprintf(stderr, "losetup: attach /dev/loop%d -> '%s': %s\n",
                          idx, argv[pos + 1], strerror(errno));
            return 1;
        }
        if (opt_show) {
            (void)printf("/dev/loop%d\n", assigned);
        }
        return 0;
    }

    (void)fprintf(stderr, "usage: losetup [-a] [-f [--show]] [-r] [-d /dev/loopN] [/dev/loopN file]\n");
    return 1;
}

/* ==================== /bin/cryptsetup ==================== */

static int crypt_cmd_format(
    const char *path,
    const char *keyfile,
    uint32_t iterations,
    bool quiet
)
{
    uint8_t pass[TU_BLK_PASS_MAX];
    size_t pass_len = 0U;

    if (!read_passphrase(keyfile, pass, &pass_len)) {
        return 1;
    }
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        (void)fprintf(stderr, "cryptsetup: cannot open '%s': %s\n", path, strerror(errno));
        micros_mcrypt_zeroize(pass, sizeof(pass));
        return 1;
    }
    struct stat st;

    if (fstat(fd, &st) != 0 || (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode))) {
        (void)fprintf(stderr, "cryptsetup: '%s' is not a regular file or block device\n", path);
        (void)close(fd);
        micros_mcrypt_zeroize(pass, sizeof(pass));
        return 1;
    }
    uint64_t backing_blocks = (uint64_t)st.st_size / (uint64_t)TU_BLK_BLOCK_SIZE;

    if (backing_blocks < TU_BLK_MIN_BACKING_BLOCKS) {
        (void)fprintf(stderr, "cryptsetup: '%s' is too small (need >= %u KiB)\n",
                      path, (unsigned)(TU_BLK_MIN_BACKING_BLOCKS * 4U));
        (void)close(fd);
        micros_mcrypt_zeroize(pass, sizeof(pass));
        return 1;
    }
    uint8_t uuid[TU_BLK_UUID_BYTES];
    uint8_t master_key[TU_BLK_KEY_BYTES];
    uint8_t salt[TU_BLK_SALT_BYTES];
    uint8_t nonce[TU_BLK_NONCE_BYTES];

    if (!fill_random_bytes(uuid, sizeof(uuid))
        || !fill_random_bytes(master_key, sizeof(master_key))
        || !fill_random_bytes(salt, sizeof(salt))
        || !fill_random_bytes(nonce, sizeof(nonce))) {
        (void)fprintf(stderr, "cryptsetup: failed to read random bytes from /dev/urandom\n");
        micros_mcrypt_zeroize(master_key, sizeof(master_key));
        micros_mcrypt_zeroize(salt, sizeof(salt));
        micros_mcrypt_zeroize(nonce, sizeof(nonce));
        micros_mcrypt_zeroize(pass, sizeof(pass));
        (void)close(fd);
        return 1;
    }
    uint8_t *blk = (uint8_t *)calloc(1U, TU_BLK_BLOCK_SIZE);

    if (blk == NULL) {
        micros_mcrypt_zeroize(master_key, sizeof(master_key));
        micros_mcrypt_zeroize(salt, sizeof(salt));
        micros_mcrypt_zeroize(nonce, sizeof(nonce));
        micros_mcrypt_zeroize(pass, sizeof(pass));
        (void)close(fd);
        return 1;
    }
    uint64_t data_blocks = 0U;
    int ce = micros_mcrypt_format_block(
        backing_blocks, iterations, uuid, master_key, salt, nonce, pass, pass_len, blk, &data_blocks
    );

    micros_mcrypt_zeroize(master_key, sizeof(master_key));
    micros_mcrypt_zeroize(salt, sizeof(salt));
    micros_mcrypt_zeroize(nonce, sizeof(nonce));
    micros_mcrypt_zeroize(pass, sizeof(pass));
    if (ce != 0) {
        (void)fprintf(stderr, "cryptsetup: format failed (err=%d)\n", ce);
        free(blk);
        (void)close(fd);
        return 1;
    }
    /* Zero blocks 1..backing_blocks-1 FIRST, then commit MCRYPT1 header at block 0 last
     * so an interrupted format never leaves a valid header over stale unzeroed blocks. */
    uint8_t *zblk = (uint8_t *)calloc(1U, TU_BLK_BLOCK_SIZE);
    bool ok = zblk != NULL;

    if (ok) {
        for (uint64_t b = 1U; b < backing_blocks; ++b) {
            if (!blk_pwrite_exact(
                    fd, b * (uint64_t)TU_BLK_BLOCK_SIZE,
                    zblk, TU_BLK_BLOCK_SIZE
                )) {
                ok = false;
                break;
            }
        }
    }
    free(zblk);
    if (ok) {
        ok = blk_pwrite_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE);
    }
    if (ok && fsync(fd) != 0) {
        ok = false;
    }
    micros_mcrypt_zeroize(blk, TU_BLK_BLOCK_SIZE);
    free(blk);
    (void)close(fd);
    if (!ok) {
        (void)fprintf(stderr, "cryptsetup: write failed on '%s': %s\n", path, strerror(errno));
        return 1;
    }
    if (!quiet) {
        (void)printf("Formatted MCRYPT1 volume '%s' (%llu data blocks, %u PBKDF2 iterations)\n",
                     path, (unsigned long long)data_blocks, iterations);
    }
    return 0;
}

static int crypt_cmd_dump(const char *path)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        (void)fprintf(stderr, "cryptsetup: cannot open '%s': %s\n", path, strerror(errno));
        return 1;
    }
    uint8_t *blk = (uint8_t *)malloc(TU_BLK_BLOCK_SIZE);

    if (blk == NULL) {
        (void)close(fd);
        return 1;
    }
    if (!blk_pread_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE)) {
        (void)fprintf(stderr, "cryptsetup: cannot read header from '%s': %s\n",
                      path, strerror(errno));
        free(blk);
        (void)close(fd);
        return 1;
    }
    (void)close(fd);

    uint32_t version = 0U;
    uint32_t sector_size = 0U;
    uint64_t backing_blocks = 0U;
    uint64_t tag_blocks = 0U;
    uint64_t data_blocks = 0U;
    uint8_t uuid[TU_BLK_UUID_BYTES];
    uint32_t slot_state[TU_BLK_KEYSLOTS];
    uint32_t slot_iters[TU_BLK_KEYSLOTS];
    int ce = micros_mcrypt_inspect_block(
        blk, &version, &sector_size, &backing_blocks, &tag_blocks, &data_blocks,
        uuid, slot_state, slot_iters
    );

    free(blk);
    if (ce != 0) {
        (void)fprintf(stderr, "cryptsetup: '%s' is not a valid MCRYPT1 volume\n", path);
        return 1;
    }
    (void)printf("MCRYPT1 header information for %s\n", path);
    (void)printf("Version:        %u\n", version);
    (void)printf("Cipher:         chacha20-poly1305\n");
    (void)printf("KDF:            pbkdf2-hmac-blake2s-256\n");
    (void)printf("Sector size:    %u\n", sector_size);
    (void)printf("UUID:           ");
    for (size_t i = 0U; i < TU_BLK_UUID_BYTES; ++i) {
        (void)printf("%02x", uuid[i]);
    }
    (void)printf("\n");
    (void)printf("Backing blocks: %llu\n", (unsigned long long)backing_blocks);
    (void)printf("Tag blocks:     %llu\n", (unsigned long long)tag_blocks);
    (void)printf("Data blocks:    %llu (%llu bytes)\n",
                 (unsigned long long)data_blocks,
                 (unsigned long long)(data_blocks * (uint64_t)TU_BLK_BLOCK_SIZE));
    for (uint32_t s = 0U; s < TU_BLK_KEYSLOTS; ++s) {
        if (slot_state[s] == 1U) {
            (void)printf("Key Slot %u:     ENABLED (iterations=%u)\n", s, slot_iters[s]);
        } else {
            (void)printf("Key Slot %u:     DISABLED\n", s);
        }
    }
    return 0;
}

static int crypt_cmd_add_key(
    const char *path,
    const char *keyfile,
    const char *new_keyfile,
    uint32_t iterations
)
{
    uint8_t cur_pass[TU_BLK_PASS_MAX];
    uint8_t new_pass[TU_BLK_PASS_MAX];
    uint8_t new_salt[TU_BLK_SALT_BYTES];
    uint8_t new_nonce[TU_BLK_NONCE_BYTES];
    size_t cur_len = 0U;
    size_t new_len = 0U;

    if (!read_passphrase(keyfile, cur_pass, &cur_len)) {
        return 1;
    }
    if (!read_passphrase(new_keyfile, new_pass, &new_len)) {
        micros_mcrypt_zeroize(cur_pass, sizeof(cur_pass));
        return 1;
    }
    if (!fill_random_bytes(new_salt, sizeof(new_salt))
        || !fill_random_bytes(new_nonce, sizeof(new_nonce))) {
        (void)fprintf(stderr, "cryptsetup: failed to read random bytes\n");
        micros_mcrypt_zeroize(cur_pass, sizeof(cur_pass));
        micros_mcrypt_zeroize(new_pass, sizeof(new_pass));
        micros_mcrypt_zeroize(new_salt, sizeof(new_salt));
        micros_mcrypt_zeroize(new_nonce, sizeof(new_nonce));
        return 1;
    }
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        (void)fprintf(stderr, "cryptsetup: cannot open '%s': %s\n", path, strerror(errno));
        micros_mcrypt_zeroize(cur_pass, sizeof(cur_pass));
        micros_mcrypt_zeroize(new_pass, sizeof(new_pass));
        micros_mcrypt_zeroize(new_salt, sizeof(new_salt));
        micros_mcrypt_zeroize(new_nonce, sizeof(new_nonce));
        return 1;
    }
    uint8_t *blk = (uint8_t *)malloc(TU_BLK_BLOCK_SIZE);

    if (blk == NULL || !blk_pread_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE)) {
        (void)fprintf(stderr, "cryptsetup: cannot read header from '%s'\n", path);
        free(blk);
        (void)close(fd);
        micros_mcrypt_zeroize(cur_pass, sizeof(cur_pass));
        micros_mcrypt_zeroize(new_pass, sizeof(new_pass));
        micros_mcrypt_zeroize(new_salt, sizeof(new_salt));
        micros_mcrypt_zeroize(new_nonce, sizeof(new_nonce));
        return 1;
    }
    uint32_t added_slot = 0U;
    int ce = micros_mcrypt_add_keyslot_block(
        blk, cur_pass, cur_len, new_pass, new_len, iterations, new_salt, new_nonce, &added_slot
    );

    micros_mcrypt_zeroize(cur_pass, sizeof(cur_pass));
    micros_mcrypt_zeroize(new_pass, sizeof(new_pass));
    micros_mcrypt_zeroize(new_salt, sizeof(new_salt));
    micros_mcrypt_zeroize(new_nonce, sizeof(new_nonce));
    if (ce != 0) {
        (void)fprintf(stderr, "cryptsetup: luksAddKey failed (err=%d)\n", ce);
        free(blk);
        (void)close(fd);
        return 1;
    }
    bool ok = blk_pwrite_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE) && fsync(fd) == 0;

    free(blk);
    (void)close(fd);
    if (!ok) {
        (void)fprintf(stderr, "cryptsetup: failed to commit updated header\n");
        return 1;
    }
    (void)printf("Key slot %u enabled.\n", added_slot);
    return 0;
}

static int crypt_cmd_kill_slot(const char *path, const char *keyfile, uint32_t slot)
{
    uint8_t pass[TU_BLK_PASS_MAX];
    size_t pass_len = 0U;

    if (!read_passphrase(keyfile, pass, &pass_len)) {
        return 1;
    }
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0) {
        (void)fprintf(stderr, "cryptsetup: cannot open '%s': %s\n", path, strerror(errno));
        micros_mcrypt_zeroize(pass, sizeof(pass));
        return 1;
    }
    uint8_t *blk = (uint8_t *)malloc(TU_BLK_BLOCK_SIZE);

    if (blk == NULL || !blk_pread_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE)) {
        (void)fprintf(stderr, "cryptsetup: cannot read header from '%s'\n", path);
        free(blk);
        (void)close(fd);
        micros_mcrypt_zeroize(pass, sizeof(pass));
        return 1;
    }
    int ce = micros_mcrypt_kill_keyslot_block(blk, pass, pass_len, slot);

    micros_mcrypt_zeroize(pass, sizeof(pass));
    if (ce != 0) {
        (void)fprintf(stderr, "cryptsetup: luksKillSlot %u failed (err=%d)\n", slot, ce);
        free(blk);
        (void)close(fd);
        return 1;
    }
    bool ok = blk_pwrite_exact(fd, 0U, blk, TU_BLK_BLOCK_SIZE) && fsync(fd) == 0;

    free(blk);
    (void)close(fd);
    if (!ok) {
        (void)fprintf(stderr, "cryptsetup: failed to commit updated header\n");
        return 1;
    }
    (void)printf("Key slot %u disabled.\n", slot);
    return 0;
}

int tu_cmd_cryptsetup(int argc, char **argv)
{
    const char *keyfile = NULL;
    const char *new_keyfile = NULL;
    uint32_t iterations = TU_BLK_DEFAULT_ITERS;
    bool readonly = false;
    bool quiet = false;
    const char *pos_args[4];
    int npos = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--batch-mode") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "--readonly") == 0) {
            readonly = true;
        } else if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--key-file") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "cryptsetup: %s requires a path\n", argv[i]);
                return 1;
            }
            keyfile = argv[++i];
        } else if (strcmp(argv[i], "--new-key-file") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "cryptsetup: --new-key-file requires a path\n");
                return 1;
            }
            new_keyfile = argv[++i];
        } else if (strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--pbkdf-iterations") == 0) {
            if (i + 1 >= argc || !parse_u32_strict(argv[i + 1], &iterations)
                || iterations == 0U
                || iterations > TU_BLK_MAX_ITERS) {
                (void)fprintf(stderr, "cryptsetup: invalid iteration count\n");
                return 1;
            }
            ++i;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            (void)printf("usage: cryptsetup [opts] <luksFormat|luksOpen|luksClose|luksDump|luksAddKey|luksKillSlot|status> ...\n");
            return 0;
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "cryptsetup: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (npos < 4) {
            pos_args[npos++] = argv[i];
        } else {
            (void)fprintf(stderr, "cryptsetup: too many arguments\n");
            return 1;
        }
    }
    if (npos < 2) {
        (void)fprintf(stderr, "usage: cryptsetup [opts] <luksFormat|luksOpen|luksClose|luksDump|luksAddKey|luksKillSlot|status> ...\n");
        return 1;
    }

    const char *action = pos_args[0];

    if (strcmp(action, "luksFormat") == 0) {
        if (npos != 2) {
            (void)fprintf(stderr, "usage: cryptsetup luksFormat [-q] [-i iters] [-d keyfile] <device>\n");
            return 1;
        }
        return crypt_cmd_format(pos_args[1], keyfile, iterations, quiet);
    }
    if (strcmp(action, "luksOpen") == 0 || strcmp(action, "open") == 0) {
        if (npos != 3) {
            (void)fprintf(stderr, "usage: cryptsetup luksOpen [-r] [-d keyfile] <device> <name>\n");
            return 1;
        }
        uint8_t pass[TU_BLK_PASS_MAX];
        size_t pass_len = 0U;

        if (!read_passphrase(keyfile, pass, &pass_len)) {
            return 1;
        }
        int rc = tu_crypt_open_fn(
            pos_args[1], pos_args[2], pass, pass_len, readonly ? MICROS_BLKDEV_RDONLY : 0U
        );

        micros_mcrypt_zeroize(pass, sizeof(pass));
        if (rc != 0) {
            (void)fprintf(stderr, "cryptsetup: luksOpen '%s' as '%s': %s\n",
                          pos_args[1], pos_args[2], strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(action, "luksClose") == 0 || strcmp(action, "close") == 0) {
        if (npos != 2) {
            (void)fprintf(stderr, "usage: cryptsetup luksClose <name>\n");
            return 1;
        }
        if (tu_crypt_close_fn(pos_args[1]) != 0) {
            (void)fprintf(stderr, "cryptsetup: luksClose '%s': %s\n",
                          pos_args[1], strerror(errno));
            return 1;
        }
        return 0;
    }
    if (strcmp(action, "status") == 0) {
        struct micros_blkdev_status st;

        if (npos != 2) {
            (void)fprintf(stderr, "usage: cryptsetup status <name>\n");
            return 1;
        }
        if (tu_crypt_status_fn(pos_args[1], &st) != 0) {
            (void)fprintf(stderr, "/dev/mapper/%s is inactive.\n", pos_args[1]);
            return 1;
        }
        (void)printf("/dev/mapper/%s is active.\n", st.name);
        (void)printf("  cipher:        chacha20-poly1305\n");
        (void)printf("  sector_size:   %u\n", st.sector_size);
        (void)printf("  size:          %llu bytes (%llu blocks)\n",
                     (unsigned long long)st.size_bytes,
                     (unsigned long long)st.data_blocks);
        (void)printf("  backing:       %s\n", st.backing_path);
        (void)printf("  mode:          %s%s\n",
                     (st.flags & MICROS_BLKDEV_RDONLY) != 0U ? "ro" : "rw",
                     (st.flags & MICROS_BLKDEV_MOUNTED) != 0U ? ",mounted" : "");
        (void)printf("  reads:         %llu\n", (unsigned long long)st.reads);
        (void)printf("  writes:        %llu\n", (unsigned long long)st.writes);
        (void)printf("  auth_failures: %llu\n", (unsigned long long)st.auth_failures);
        return 0;
    }
    if (strcmp(action, "luksDump") == 0) {
        if (npos != 2) {
            (void)fprintf(stderr, "usage: cryptsetup luksDump <device>\n");
            return 1;
        }
        return crypt_cmd_dump(pos_args[1]);
    }
    if (strcmp(action, "luksAddKey") == 0) {
        if (npos != 2) {
            (void)fprintf(stderr, "usage: cryptsetup luksAddKey [-i iters] [-d keyfile] [--new-key-file path] <device>\n");
            return 1;
        }
        return crypt_cmd_add_key(pos_args[1], keyfile, new_keyfile, iterations);
    }
    if (strcmp(action, "luksKillSlot") == 0) {
        uint32_t slot = 0U;

        if (npos != 3 || !parse_u32_strict(pos_args[2], &slot)) {
            (void)fprintf(stderr, "usage: cryptsetup luksKillSlot [-d keyfile] <device> <slot>\n");
            return 1;
        }
        return crypt_cmd_kill_slot(pos_args[1], keyfile, slot);
    }
    (void)fprintf(stderr, "cryptsetup: unknown command '%s'\n", action);
    return 1;
}
