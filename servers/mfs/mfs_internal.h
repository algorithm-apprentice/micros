#ifndef MICROS_SERVERS_MFS_MFS_INTERNAL_H
#define MICROS_SERVERS_MFS_MFS_INTERNAL_H

#include "servers/mfs/mfs_core.h"

/* The target and supported native builds store the disk structs little-endian. */
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "MFS requires little-endian storage");
_Static_assert(sizeof(union mfs_block) == MFS_BLOCK_SIZE, "MFS block size");

struct mfs_reply {
    uint32_t aux[3];
    uint64_t value[3];
};

struct mfs_request {
    struct mfs_state *state;
    const struct mfs_backend *backend;
    const struct ipc_message *message;
    struct mfs_reply reply;
};

bool mfs_bytes_are_zero(const void *storage, size_t length);
uint32_t mfs_read_u32_le(const uint8_t *bytes);
uint64_t mfs_read_u64_le(const uint8_t *bytes);
void mfs_write_u32_le(uint8_t *bytes, uint32_t value);
void mfs_write_u64_le(uint8_t *bytes, uint64_t value);

bool mfs_bitmap_get(const uint8_t *map, uint32_t bit);
void mfs_bitmap_set(uint8_t *map, uint32_t bit);
void mfs_bitmap_clear(uint8_t *map, uint32_t bit);
uint64_t mfs_checksum(const void *bytes, size_t length);
uint32_t mfs_data_end(const struct mfs_state *state);
bool mfs_data_block_valid(const struct mfs_state *state, uint32_t block);

/* Edits are private until the journal commits; discarding them needs no I/O. */
const union mfs_block *mfs_read_block(
    struct mfs_request *request, uint32_t block, union mfs_block *scratch
);
union mfs_block *mfs_edit_block(struct mfs_request *request, uint32_t block);
union mfs_block *mfs_zero_block(struct mfs_request *request, uint32_t block);
enum mfs_result mfs_commit(struct mfs_request *request);
enum mfs_result mfs_replay(struct mfs_request *request);
enum mfs_result mfs_finish_replay(struct mfs_request *request);
bool mfs_load_metadata(struct mfs_request *request);

const struct mfs_disk_inode *mfs_inode(struct mfs_request *request, uint32_t ino);
struct mfs_disk_inode *mfs_edit_inode(struct mfs_request *request, uint32_t ino);
bool mfs_inode_allocated(struct mfs_request *request, uint32_t ino);
enum mfs_result mfs_get_node(struct mfs_request *request, size_t offset, uint32_t *ino);
enum mfs_result mfs_alloc_inode(struct mfs_request *request, uint32_t *ino);
enum mfs_result mfs_reclaim_inode(struct mfs_request *request, uint32_t ino);
enum mfs_result mfs_get_file_block(
    struct mfs_request *request, uint32_t ino, uint32_t logical, uint32_t *physical
);
enum mfs_result mfs_ensure_file_block(
    struct mfs_request *request, uint32_t ino, uint32_t logical, uint32_t *physical
);
enum mfs_result mfs_trim_file(struct mfs_request *request, uint32_t ino, uint64_t size);
enum mfs_result mfs_count_inode_blocks(
    struct mfs_request *request, uint32_t ino, uint64_t *count
);
void mfs_note_access(struct mfs_state *state, uint32_t ino, uint64_t timestamp);
enum mfs_result mfs_sync_access(struct mfs_request *request);
enum mfs_result mfs_read_file(
    struct mfs_request *request, uint32_t ino, uint64_t offset, size_t length
);
enum mfs_result mfs_write_file(
    struct mfs_request *request, uint32_t ino, uint64_t offset, size_t length, uint64_t timestamp
);

uint16_t mfs_dirent_type(uint32_t mode);
bool mfs_name_valid(const char *bytes, size_t length);
bool mfs_dirent_is_dot(const struct mfs_dirent *entry);
bool mfs_dirent_is_dotdot(const struct mfs_dirent *entry);
bool mfs_dirent_shape_valid(struct mfs_request *request, const struct mfs_dirent *entry);
enum mfs_result mfs_initialize_directory(struct mfs_request *request, uint32_t ino, uint32_t parent);

enum mfs_result mfs_mkfs(struct mfs_request *request);
enum mfs_result mfs_mount(struct mfs_request *request);
enum mfs_result mfs_unmount(struct mfs_request *request);
enum mfs_result mfs_fsync(struct mfs_request *request);
enum mfs_result mfs_check_volume(
    struct mfs_request *request, bool repair, bool preserve_orphans
);

enum mfs_result mfs_lookup(struct mfs_request *request);
enum mfs_result mfs_create(struct mfs_request *request);
enum mfs_result mfs_link(struct mfs_request *request);
enum mfs_result mfs_unlink(struct mfs_request *request);
enum mfs_result mfs_rename(struct mfs_request *request);
enum mfs_result mfs_getdents(struct mfs_request *request);
enum mfs_result mfs_putnode(struct mfs_request *request);

enum mfs_result mfs_read(struct mfs_request *request);
enum mfs_result mfs_write(struct mfs_request *request);
enum mfs_result mfs_readlink(struct mfs_request *request);
enum mfs_result mfs_truncate(struct mfs_request *request);
enum mfs_result mfs_stat(struct mfs_request *request);
enum mfs_result mfs_statvfs(struct mfs_request *request);
enum mfs_result mfs_setattr(struct mfs_request *request);
enum mfs_result mfs_lock(struct mfs_request *request);
enum mfs_result mfs_lock_apply(
    struct mfs_request *request, uint32_t op, const struct mfs_lock *wanted
);
enum mfs_result mfs_swap_map(struct mfs_request *request);
enum mfs_result mfs_swap_unpin(struct mfs_request *request);
enum mfs_result mfs_reopen(struct mfs_request *request);
enum mfs_result mfs_repin_swap(struct mfs_request *request);
void mfs_purge_locks(struct mfs_state *state, uint32_t ino);

bool mfs_cache_read_page(
    struct mfs_request *request, uint32_t page, uint8_t out[MFS_BLOCK_SIZE]
);
bool mfs_cache_write_page(
    struct mfs_request *request, uint32_t page, const uint8_t in[MFS_BLOCK_SIZE], bool fua
);

enum mfs_result ext2_root_mount(
    struct mfs_request *request, const uint8_t block0[MFS_BLOCK_SIZE]
);
enum mfs_result ext2_root_dispatch(struct mfs_request *request);
bool ext2_root_putnode_needs_io(
    const struct mfs_state *state, const struct ipc_message *request
);

#endif
