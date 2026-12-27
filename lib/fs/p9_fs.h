#ifndef MICROS_LIB_FS_P9_FS_H
#define MICROS_LIB_FS_P9_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/p9_wire.h"
#include "micros/platform_control.h"
#include "micros/userfs.h"

/*
 * Independent freestanding pure user-space 9P2000.L filesystem engine
 * (Milestone 27.1, ADR-0277) over a generic 9P RPC transaction callback.
 * Uses canonical 9P qid.path values as node_ids across all ops, enforces POSIX
 * DAC (including intermediate X_OK and sticky-bit checks), follows symlinks up
 * to P9_FS_MAX_SYMLINKS respecting USERFS_FLAG_NOFOLLOW, paginates 64-bit host
 * Treaddir cookies via sequential cursors, and supports atomic SEF Live Update
 * handle serialization.
 */

enum {
    P9_FS_NODE_CAP = 48U,
    P9_FS_MAX_SYMLINKS = 8U,
    P9_FS_SER_MAGIC = 0x50395331U, /* 'P9S1' */
    P9_FS_SER_VERSION = 1U,
};

struct p9_fs_io {
    void *ctx;
    bool (*transact)(
        void *ctx,
        const uint8_t *tx,
        uint32_t tx_len,
        uint8_t *rx,
        uint32_t rx_cap,
        uint32_t *rx_len_out
    );
};

struct p9_fs_node {
    uint8_t in_use;
    uint8_t is_dir;
    uint8_t io_mode;
    uint8_t reserved;
    uint32_t walk_fid;
    uint32_t io_fid;
    uint32_t iounit;
    uint32_t last_use;
    uint64_t node_id;
    uint64_t qid_path;
    uint64_t readdir_idx;
    uint64_t readdir_p9_off;
    char rel_path[USERFS_PATH_MAX];
};

struct p9_fs_state {
    bool initialized;
    bool readonly;
    uint32_t msize;
    uint32_t next_fid;
    uint32_t use_seq;
    uint16_t next_tag;
    uint16_t reserved;
    struct p9_fs_node nodes[P9_FS_NODE_CAP];
    uint8_t tx_buf[P9_MAX_MESSAGE_SIZE];
    uint8_t rx_buf[P9_MAX_MESSAGE_SIZE];
    char walk_cur[USERFS_PATH_MAX];
    char walk_next[USERFS_PATH_MAX];
    char walk_dir[USERFS_PATH_MAX];
    char sym_buf[USERFS_PATH_MAX];
    char scratch_path0[USERFS_PATH_MAX];
    char scratch_path1[USERFS_PATH_MAX];
};

bool p9_fs_mount(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    uint32_t max_message_size,
    bool readonly
);

uint64_t p9_fs_root_node_id(const struct p9_fs_state *fs);

bool p9_fs_set_readonly(
    struct p9_fs_state *fs,
    bool readonly
);

void p9_fs_unmount(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io
);

void p9_fs_handle_request(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const struct userfs_req *req,
    struct userfs_resp *resp
);

bool p9_fs_serialize(
    const struct p9_fs_state *fs,
    uint8_t *buf,
    size_t buf_cap,
    size_t *out_len
);

/* Must be called after p9_fs_mount() succeeded on the live 9P transport. */
bool p9_fs_deserialize(
    struct p9_fs_state *fs,
    const struct p9_fs_io *io,
    const uint8_t *buf,
    size_t len
);

#endif
