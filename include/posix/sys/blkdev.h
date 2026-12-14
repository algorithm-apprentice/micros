#ifndef _MICROS_POSIX_SYS_BLKDEV_H
#define _MICROS_POSIX_SYS_BLKDEV_H

#include <stddef.h>
#include <stdint.h>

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

int micros_loop_attach(
    int loop_index,
    const char *backing_path,
    unsigned int flags,
    int *assigned_index_out
);
int micros_loop_detach(int loop_index);
int micros_loop_find_free(void);
int micros_loop_status(int loop_index, struct micros_blkdev_status *status_out);

int micros_crypt_open(
    const char *backing_path,
    const char *map_name,
    const void *passphrase,
    size_t passphrase_len,
    unsigned int flags
);
int micros_crypt_close(const char *map_name);
int micros_crypt_status(const char *map_name, struct micros_blkdev_status *status_out);

#endif
