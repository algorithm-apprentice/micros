#ifndef MICROS_SERVERS_VFS_INTERNAL_H
#define MICROS_SERVERS_VFS_INTERNAL_H

#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_sandbox.h"
#include "micros/mfs.h"
#if MICROS_VFS_BUILTIN_SECONDARY_FS
#include "micros/p9_wire.h"
#endif

/*
 * Shared single-threaded scratch arena for mutually-exclusive secondary FS backends
 * (ext2, 9p, mfs_blk, vfat; ADR-0273 / ADR-0277). In FULL_OS builds where
 * ext2/vfat/9p run as decoupled user-space RS daemons, only mfsb remains.
 */
union vfs_mfsb_blk_scratch {
    uint8_t bytes[MFS_BLOCK_SIZE];
    struct mfs_superblock sb;
    struct mfs_disk_inode inodes[MFS_BLOCK_SIZE / sizeof(struct mfs_disk_inode)];
    struct mfs_dirent dirents[MFS_DIRENTS_PER_BLOCK];
    uint32_t ptrs[MFS_INDIRECT_ENTRIES];
};

union vfs_fs_scratch {
    struct {
        union vfs_mfsb_blk_scratch blk0;
        union vfs_mfsb_blk_scratch blk1;
        union vfs_mfsb_blk_scratch blk2;
        struct mfs_disk_inode ino_main;
        struct mfs_disk_inode ino_aux0;
        struct mfs_disk_inode ino_aux1;
        struct mfs_disk_inode ino_aux2;
        struct mfs_disk_inode ino_helper;
    } mfsb;
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    struct {
        uint8_t blk0[EXT2_MAX_BLOCK_SIZE];
        uint8_t blk1[EXT2_MAX_BLOCK_SIZE];
        uint8_t blk2[EXT2_MAX_BLOCK_SIZE];
        uint8_t blk3[EXT2_MAX_BLOCK_SIZE];
        uint8_t ind_free_buf[EXT2_MAX_BLOCK_SIZE];
        uint8_t sb_buf[EXT2_SUPER_SIZE];
        struct ext2_inode ino_main;
        struct ext2_inode ino_aux0;
        struct ext2_inode ino_aux1;
        struct ext2_inode ino_aux2;
        char name_tmp[VFS_NAME_MAX + 1U];
    } ext2;
    struct {
        uint8_t tx_buf[P9_MAX_MESSAGE_SIZE];
        uint8_t rx_buf[P9_MAX_MESSAGE_SIZE];
    } p9;
    struct {
        uint8_t sec0[FAT32_SECTOR_SIZE];
        uint8_t sec1[FAT32_SECTOR_SIZE];
        uint8_t fat_sec[FAT32_SECTOR_SIZE];
        uint8_t lfn_entries[FAT32_MAX_LFN_ENTRIES + 1U][FAT32_DIRENT_SIZE];
        char scan_name[VFS_NAME_MAX + 1U];
        char lfn_accum[264];
    } vfat;
#endif
};

extern union vfs_fs_scratch vfs_fs_scratch_arena;

#define VFS_RAMFS_ROOT_NODE \
    UINT64_C(0x0000000100000000)

enum {
    /* Internal in-process VFS backend dirent record (u64 node, u32 mode, u32 len, name[255], pad). */
    VFS_BACKEND_DIRENT_SIZE = 272,
};

void vfs_zero_bytes(void *storage, size_t size);

void vfs_copy_bytes(
    void *destination,
    const void *source,
    size_t size
);

bool vfs_bytes_are_zero(
    const void *storage,
    size_t size
);

bool vfs_endpoint_is_canonical(
    endpoint_t endpoint
);

size_t vfs_endpoint_slot(
    endpoint_t endpoint
);

bool vfs_state_header_is_valid(
    const struct vfs_state *state
);

bool vfs_ramfs_handle_is_canonical(uint64_t node);
bool vfs_filesystem_node_is_valid(const struct vfs_state *state, uint64_t node);

uint64_t vfs_file_size_limit(const struct vfs_state *state);
uint64_t vfs_node_file_size_limit(const struct vfs_state *state, uint64_t node);
uint64_t vfs_directory_end(const struct vfs_state *state);
uint64_t vfs_node_directory_end(const struct vfs_state *state, uint64_t node);

bool vfs_mode_is_canonical(uint32_t mode);

bool vfs_mode_is_directory(uint32_t mode);

bool vfs_mode_is_fifo(uint32_t mode);

bool vfs_mode_is_symlink(uint32_t mode);

bool vfs_mode_is_socket(uint32_t mode);

bool vfs_reference_is_valid(
    uint16_t reference,
    size_t capacity
);

uint64_t vfs_tty_request_id_successor(
    uint64_t request_id
);

bool vfs_ramfs_response_fields_are_zero(
    const struct vfs_ramfs_response *response
);

void vfs_prepare_result(
    const struct vfs_request *request,
    enum vfs_result result,
    struct vfs_result_action *action
);

void vfs_prepare_control_result(
    const struct vfs_control_request *request,
    enum vfs_control_result result,
    struct vfs_control_result_action *action
);

size_t vfs_descriptor_user_count(
    const struct vfs_state *state,
    size_t open_file_slot
);

size_t vfs_vnode_user_count(
    const struct vfs_state *state,
    size_t vnode_slot
);

bool vfs_find_process(
    const struct vfs_state *state,
    endpoint_t endpoint,
    size_t *process_slot
);

bool vfs_find_free_open_files(
    const struct vfs_state *state,
    size_t required,
    size_t *slots
);

enum vfs_core_error vfs_putnode(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint32_t count
);

enum vfs_core_error vfs_release_vnode_reference(
    struct vfs_state *state,
    size_t vnode_slot,
    const struct vfs_io *io
);

enum vfs_core_error vfs_release_open_file_reference(
    struct vfs_state *state,
    size_t open_file_slot,
    const struct vfs_io *io
);

bool vfs_find_free_descriptor(
    const struct vfs_state *state,
    size_t process_slot,
    size_t min_descriptor,
    size_t *descriptor
);

enum vfs_core_error vfs_close_descriptor(
    struct vfs_state *state, size_t process_slot, uint32_t descriptor,
    const struct vfs_io *io
);

bool vfs_find_free_vnode(
    const struct vfs_state *state,
    size_t *vnode_slot
);

size_t vfs_free_vnode_count(
    const struct vfs_state *state
);

bool vfs_find_vnode_by_node(
    const struct vfs_state *state,
    uint64_t node,
    size_t *vnode_slot
);

enum vfs_result vfs_resolve_descriptor(
    struct vfs_state *state,
    size_t process_slot,
    uint32_t descriptor,
    size_t *open_file_slot,
    struct vfs_open_file **open_file
);

enum vfs_core_error vfs_create_backend_grant(
    struct vfs_state *state,
    const struct vfs_io *io,
    endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    grant_t *grant,
    enum vfs_result *result
);

enum vfs_core_error vfs_revoke_backend_grant(
    const struct vfs_io *io,
    grant_t grant
);

enum vfs_core_error vfs_copy_application_path(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    enum vfs_result *result
);

enum vfs_core_error vfs_validate_application_range(
    const struct vfs_request *request,
    const struct vfs_io *io,
    uint32_t permission,
    enum vfs_result *result
);

bool vfs_namespace_response_node_is_valid(
    const struct vfs_state *state,
    const struct vfs_ramfs_response *response
);

enum vfs_core_error vfs_namespace_integrate_vnode(
    struct vfs_state *state,
    const struct vfs_ramfs_response *response,
    size_t reserved_vnode_slot,
    const struct vfs_io *io,
    size_t *vnode_slot
);

enum vfs_core_error vfs_namespace_handle_open(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

bool vfs_console_path_is_selected(const uint8_t *path, uint32_t length);

bool vfs_pty_path_is_selected(const uint8_t *path, uint32_t length);
bool vfs_ctty_path_is_selected(const uint8_t *path, uint32_t length);
bool vfs_process_is_chrooted(
    const struct vfs_state *state,
    size_t process_slot
);
bool vfs_console_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_pty_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_ctty_path_selected_for(
    const struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_path_is_selected(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_path_is_dir(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_canonicalize_path(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const uint8_t *path,
    uint32_t length,
    char *out,
    size_t cap,
    size_t *len_out,
    bool *is_proc_out
);

struct vfs_unveil_lookup_target {
    bool has_parent;
    uint8_t parent_mount_id;
    uint64_t parent_node;
    char leaf[VFS_UNVEIL_NAME_CAP];
    size_t leaf_len;
};

enum vfs_core_error vfs_namespace_lookup_for_unveil(
    struct vfs_state *state,
    const struct vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result,
    uint8_t *mount_id_out,
    struct vfs_unveil_lookup_target *target_out
);
bool vfs_virtual_open_file_is_dir(const struct vfs_open_file *file);
bool vfs_virtual_file_is_valid(const struct vfs_open_file *file);
void vfs_virtual_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    const struct vfs_request *request,
    struct vfs_result_action *action
);
void vfs_virtual_path_metadata(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
void vfs_virtual_fstat(
    const struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *file,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_virtual_readlink(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_result vfs_virtual_seek(
    const struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_virtual_transfer(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
uint16_t vfs_pty_for_session(const struct vfs_state *state, uint64_t session);
bool vfs_has_console(const struct vfs_state *state, const struct vfs_process_record *process);
bool vfs_is_background_tty(
    const struct vfs_state *state, size_t process_slot, const struct vfs_open_file *file
);
bool vfs_park_bg_job(
    struct vfs_state *state, size_t process_slot, const struct vfs_open_file *file,
    const struct vfs_request *request, bool is_ttou, const struct vfs_io *io,
    enum vfs_result *immediate_result
);
bool vfs_pty_post_signal(struct vfs_pty *pair, uint8_t signal_event, const struct vfs_io *io);
enum vfs_core_error vfs_pty_detach_session(
    struct vfs_pty *pair, const struct vfs_io *io, bool manager_closed
);
enum vfs_core_error vfs_pty_job(
    struct vfs_state *state, const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);
bool vfs_kind_is_pty(enum vfs_object_kind kind);
bool vfs_pty_state_is_valid(const struct vfs_state *state);
bool vfs_pty_file_is_valid(const struct vfs_state *state, const struct vfs_open_file *file);

void vfs_pty_open(
    struct vfs_state *state, size_t process_slot, size_t descriptor, size_t file_slot,
    const struct vfs_request *request, struct vfs_result_action *action
);
void vfs_pty_path_metadata(
    const struct vfs_state *state, size_t process_slot, const struct vfs_request *request,
    struct vfs_result_action *action
);
void vfs_pty_fstat(
    const struct vfs_state *state, const struct vfs_open_file *file,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_pty_ioctl(
    struct vfs_state *state, size_t process_slot, const struct vfs_open_file *file,
    const struct vfs_request *request, const struct vfs_io *io, struct vfs_result_action *action
);
enum vfs_core_error vfs_pty_transfer(
    struct vfs_state *state, size_t process_slot, const struct vfs_open_file *file,
    const struct vfs_request *request, const struct vfs_io *io, bool allow_bg,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_pty_release(
    struct vfs_state *state, const struct vfs_open_file *file, const struct vfs_io *io
);
enum vfs_core_error vfs_pty_cancel(
    struct vfs_state *state, size_t process_slot, const struct vfs_io *io, bool interrupted
);
enum vfs_core_error vfs_pty_wake(
    struct vfs_state *state, uint16_t pair, const struct vfs_io *io
);

void vfs_console_open(
    struct vfs_state *state, size_t process_slot, size_t descriptor, size_t open_file_slot,
    const struct vfs_request *request, struct vfs_result_action *action
);

enum vfs_core_error vfs_copy_tty_control_buffer(
    const struct vfs_request *request, const struct vfs_io *io,
    enum vfs_client_direction direction, void *buffer, size_t size, struct vfs_result_action *action
);
enum vfs_core_error vfs_tty_handle_ioctl(
    struct vfs_state *state, size_t process_slot, const struct vfs_request *request,
    const struct vfs_io *io, bool allow_bg, struct vfs_result_action *action
);

enum vfs_core_error vfs_console_call(
    const struct vfs_io *io, const struct vfs_tty_request *request,
    struct vfs_tty_response *response
);


enum vfs_core_error vfs_io_handle_map_io(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_release_process_map_pins(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
);

enum vfs_core_error vfs_namespace_handle_mkdir(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_chdir(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_chroot(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_stat(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_symlink(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_readlink(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_unlink_or_rmdir(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_rename(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_link(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_truncate(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_mkfifo(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_truncate_node(
    struct vfs_state *state,
    uint64_t node,
    uint64_t new_size,
    const struct vfs_io *io,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_write_core(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_namespace_handle_sync(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_query_statvfs(
    struct vfs_state *state,
    const struct vfs_io *io,
    bool synthetic_dev,
    uint8_t mount_id,
    struct vfs_statvfs *out,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_handle_statvfs(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_namespace_handle_quiesce(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_descriptor_handle_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_descriptor_handle_pipe(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_pipe_handle_fifo_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t vnode_slot,
    uint8_t mount_id,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_pipe_handle_transfer(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_pipe_release_end(
    struct vfs_state *state,
    size_t pipe_slot,
    uint32_t access,
    const struct vfs_io *io
);

enum vfs_core_error vfs_pipe_cancel_wait(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    uint16_t *reference
);

enum vfs_core_error vfs_pipe_wake(
    struct vfs_state *state, uint16_t reference, const struct vfs_io *io
);

bool vfs_pipe_state_is_valid(const struct vfs_state *state);
/* Complete VFS state validation is diagnostic-only (vfs_state_validate). */

enum vfs_core_error vfs_namespace_mount(
    struct vfs_state *state,
    const struct vfs_io *io
);

size_t vfs_vnode_hash_bucket(uint64_t node);
void vfs_vnode_hash_insert(struct vfs_state *state, size_t vnode_slot);
void vfs_vnode_hash_remove(struct vfs_state *state, size_t vnode_slot);

enum vfs_core_error vfs_io_handle_close(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

bool vfs_node_is_pcacheable(const struct vfs_state *state, uint64_t node);
void vfs_pcache_on_truncate(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t new_size
);
void vfs_pcache_invalidate(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node,
    uint64_t start_page_index
);
void vfs_pcache_drop_clean(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_proc_sys_handle_vm_drop_caches_write(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_io_handle_regular_read(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_io_handle_regular_write(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_io_handle_getdents(
    struct vfs_state *state,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_io_handle_transfer(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_flock_handle(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_flock_release_process_vnode(
    struct vfs_state *state,
    size_t process_slot,
    uint16_t vnode,
    const struct vfs_io *io
);

enum vfs_core_error vfs_flock_release_ofd(
    struct vfs_state *state,
    uint16_t open_file_ref,
    uint16_t vnode,
    const struct vfs_io *io
);

enum vfs_core_error vfs_flock_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
);

static inline uint8_t vfs_open_flags_to_fd_flags(uint32_t open_flags)
{
    return (uint8_t)(
        ((open_flags & VFS_OPEN_CLOEXEC) != 0 ? VFS_FD_CLOEXEC : 0U)
        | ((open_flags & VFS_OPEN_CLOFORK) != 0 ? VFS_FD_CLOFORK : 0U)
    );
}

bool vfs_flock_state_is_valid(const struct vfs_state *state);

enum vfs_core_error vfs_poll_handle(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_poll_wake(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_poll_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
);

bool vfs_poll_state_is_valid(const struct vfs_state *state);

enum vfs_core_error vfs_namespace_create_socket_node(
    struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct vfs_io *io,
    uint64_t *node_out,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_lookup_socket_node(
    struct vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct vfs_io *io,
    uint64_t *node_out,
    enum vfs_result *result
);

bool vfs_net_ctl_parse(
    const char *buf,
    size_t len,
    struct net_config_req *out
);

bool vfs_perf_ctl_parse(
    const char *buf,
    size_t len,
    struct perf_control_req *req_out,
    uint64_t *target_pid_out
);

enum vfs_core_error vfs_virtual_release(
    struct vfs_state *state,
    const struct vfs_open_file *slot_ptr,
    const struct vfs_open_file *closing,
    const struct vfs_io *io
);

bool vfs_fb_input_is_special(uint16_t special);

void vfs_fb_input_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    uint16_t special,
    uint32_t mode,
    const struct vfs_request *request,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_fb_input_transfer(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    bool is_write,
    bool is_positional,
    uint64_t explicit_offset,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_fb_input_ioctl(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

void vfs_fb_input_poll_ready(
    const struct vfs_state *state,
    const struct vfs_open_file *file,
    bool *in_ready_out,
    bool *out_ready_out
);

enum vfs_core_error vfs_fb_input_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
);

enum vfs_core_error vfs_fb_input_on_close(
    struct vfs_state *state,
    const struct vfs_open_file *slot_ptr,
    const struct vfs_open_file *closing,
    const struct vfs_io *io
);

enum vfs_core_error vfs_fb_input_on_process_exit(
    struct vfs_state *state,
    endpoint_t exiting_ep,
    const struct vfs_io *io
);

size_t vfs_fb_input_format_proc_vt(
    const struct vfs_state *state,
    char *buf,
    size_t cap
);

/* Acyclic VFS <-> User-Space Filesystem Server Bridge (ADR-0273) */
void vfs_userfs_driver_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    uint32_t mode,
    const struct vfs_request *request,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_userfs_driver_transfer(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    bool is_write,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
bool vfs_userfs_find_registered_for_mount(
    const struct vfs_state *state,
    const char *fstype,
    const char *source,
    uint8_t *slot_out,
    bool *readonly_out
);
void vfs_userfs_bind_mount(struct vfs_state *state, uint8_t slot_id, uint8_t mount_id);
enum vfs_core_error vfs_userfs_unbind_mount(
    struct vfs_state *state,
    uint8_t slot_id,
    const struct vfs_io *io
);
bool vfs_userfs_mount_is_busy(const struct vfs_state *state, uint8_t mount_id);
bool vfs_userfs_mount_has_writers(const struct vfs_state *state, uint8_t mount_id);
void vfs_userfs_poll_ready(
    const struct vfs_state *state,
    const struct vfs_open_file *file,
    bool *in_ready_out,
    bool *out_ready_out
);
enum vfs_core_error vfs_userfs_on_close(
    struct vfs_state *state,
    const struct vfs_open_file *slot_ptr,
    const struct vfs_open_file *closing,
    const struct vfs_io *io
);
enum vfs_core_error vfs_userfs_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
);
enum vfs_core_error vfs_userfs_on_process_exit(
    struct vfs_state *state,
    size_t process_slot,
    endpoint_t exiting_ep,
    const struct vfs_io *io
);
bool vfs_userfs_state_names_process(const struct vfs_state *state, endpoint_t ep);
void vfs_userfs_clear_proc_cwd(struct vfs_state *state, size_t process_slot);
void vfs_userfs_inherit_cwd(struct vfs_state *state, size_t parent_slot, size_t child_slot);
bool vfs_userfs_rewrite_escaped_relpath(
    const struct vfs_state *state,
    size_t process_slot,
    bool use_dirfd,
    uint32_t dirfd,
    const uint8_t *raw_path,
    uint8_t *out_buf,
    size_t out_cap,
    uint32_t *out_len_with_nul
);
bool vfs_userfs_try_handle_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    enum vfs_core_error *err_out
);

enum vfs_core_error vfs_socket_handle(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_socket_handle_rw(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_socket_handle_send(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_socket_handle_recv(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_socket_release(
    struct vfs_state *state,
    size_t socket_slot,
    const struct vfs_io *io
);

enum vfs_core_error vfs_socket_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
);

enum vfs_core_error vfs_socket_wake(
    struct vfs_state *state,
    uint16_t socket_ref,
    const struct vfs_io *io
);

void vfs_socket_poll_masks(
    const struct vfs_state *state,
    uint16_t socket_ref,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
);

void vfs_socket_enqueue_waiter(
    struct vfs_state *state,
    size_t process_slot,
    uint16_t socket_ref,
    bool is_tx,
    const struct vfs_socket_waiter *waiter
);

void vfs_socket_unlink_waiter(
    struct vfs_state *state,
    size_t process_slot
);

bool vfs_socket_find_unix_bound(
    const struct vfs_state *state,
    uint64_t node,
    uint16_t *socket_ref
);

void vfs_socket_fill_addr_wire(
    const struct vfs_socket *sock,
    bool peer_addr,
    struct vfs_socket_addr_wire *out
);

bool vfs_socket_state_is_valid(const struct vfs_state *state);

/* Optional NET server socket delegation (servers/vfs/vfs_net.c) */
bool vfs_net_is_active(
    const struct vfs_state *state,
    const struct vfs_io *io
);
enum vfs_core_error vfs_net_handle_create(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_net_handle_socket(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    struct vfs_socket *sock,
    uint16_t sock_ref,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_net_handle_rw(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    struct vfs_socket *sock,
    uint16_t sock_ref,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
void vfs_net_release_socket(
    struct vfs_state *state,
    struct vfs_socket *sock,
    const struct vfs_io *io
);
void vfs_net_poll_masks(
    const struct vfs_socket *sock,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
);
void vfs_net_refresh_poll_masks(
    struct vfs_state *state,
    const struct vfs_io *io
);
enum vfs_core_error vfs_net_on_notification(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_console_handle_read(
    struct vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    enum vfs_result *immediate_result,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_console_handle_write(
    struct vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    bool allow_bg,
    enum vfs_result *immediate_result
);

bool vfs_pending_is_tty_active_state(enum vfs_pending_state st);
bool vfs_pending_is_tty_queued_state(enum vfs_pending_state st);
bool vfs_pending_is_mfs_active_state(enum vfs_pending_state st);
bool vfs_pending_is_mfs_queued_state(enum vfs_pending_state st);

size_t vfs_find_free_pending_slot(const struct vfs_state *state);
size_t vfs_find_pending_by_endpoint(const struct vfs_state *state, endpoint_t endpoint);
size_t vfs_find_tty_pending_by_endpoint(const struct vfs_state *state, endpoint_t endpoint);
bool vfs_endpoint_has_tty_pending(const struct vfs_state *state, endpoint_t endpoint);
bool vfs_endpoint_has_any_pending(const struct vfs_state *state, endpoint_t endpoint);
bool vfs_descriptor_has_pending(
    const struct vfs_state *state,
    endpoint_t endpoint,
    uint32_t descriptor
);
bool vfs_vnode_has_pending_mfs(
    const struct vfs_state *state,
    uint16_t vnode_ref
);
bool vfs_has_any_pending_mfs(const struct vfs_state *state);
bool vfs_pending_has_grant(const struct vfs_state *state, grant_t grant);

enum vfs_core_error vfs_io_drain_mfs_if_needed(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_io_cleanup_mfs_pending(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool send_interrupted
);

enum vfs_core_error vfs_console_cleanup_pending_operation(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool *debt
);

enum vfs_core_error vfs_console_cancel_or_collect(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    bool *debt,
    struct vfs_tty_response *completion
);

enum vfs_core_error vfs_console_handle_notification(
    struct vfs_state *state,
    uint64_t events,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum vfs_core_error vfs_console_begin_test_drain(
    struct vfs_state *state,
    uint64_t reply_token,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
#endif

enum vfs_core_error vfs_process_attach_console(
    struct vfs_state *state,
    endpoint_t endpoint,
    uint16_t root_vnode,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_process_share_descriptor(
    struct vfs_state *state,
    endpoint_t source_endpoint,
    uint32_t source_descriptor,
    endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_process_detach(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_process_exit(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_process_interrupt(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_process_check_tty(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_process_sync_job_state(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_process_pop_bg_ttin(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

bool vfs_cred_in_group(
    const struct vfs_process_record *proc,
    uint32_t gid,
    bool use_real_ids
);

bool vfs_cred_check_permission(
    const struct vfs_process_record *proc,
    uint32_t node_mode,
    uint32_t node_uid,
    uint32_t node_gid,
    uint32_t want_rwx,
    bool use_real_ids
);

bool vfs_cred_sticky_allows_delete(
    const struct vfs_process_record *proc,
    uint32_t dir_mode,
    uint32_t dir_uid,
    uint32_t target_uid
);

void vfs_cred_apply_create_attrs(
    const struct vfs_process_record *proc,
    uint32_t parent_mode,
    uint32_t parent_gid,
    bool is_dir,
    uint32_t req_mode,
    uint32_t *out_mode,
    uint32_t *out_uid,
    uint32_t *out_gid
);

void vfs_cred_copy_process(
    struct vfs_process_record *dst,
    const struct vfs_process_record *src
);

enum vfs_core_error vfs_namespace_query_stat_meta(
    struct vfs_state *state,
    uint64_t node,
    const struct vfs_io *io,
    struct vfs_ramfs_response *meta_out,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_write_stat_info(
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action,
    uint32_t nlink,
    uint64_t atime_ns,
    uint64_t mtime_ns,
    uint64_t ctime_ns,
    uint32_t dev
);

enum vfs_core_error vfs_namespace_lookup_path_ex(
    struct vfs_state *state,
    const struct vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result,
    uint8_t *mount_id_out
);

enum vfs_core_error vfs_namespace_lookup_mount_target(
    struct vfs_state *state,
    const struct vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result,
    uint8_t *mount_id_out,
    bool *crossed_symlink_out
);

enum vfs_core_error vfs_namespace_lookup_path_at(
    struct vfs_state *state,
    const struct vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_lookup_path_checked(
    struct vfs_state *state,
    const struct vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result
);

enum vfs_core_error vfs_namespace_lookup_child(
    struct vfs_state *state,
    uint64_t parent_node,
    uint64_t root_node,
    const uint8_t *name,
    size_t name_length,
    const struct vfs_io *io,
    struct vfs_ramfs_response *response,
    enum vfs_result *result
);

enum vfs_core_error vfs_cred_handle_umask(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_cred_handle_chmod(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_cred_handle_chown(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_cred_handle_access(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_cred_handle_utimens(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_cred_handle_sync(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_cred_handle_sync_clock(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

void vfs_rlimit_init_defaults(
    struct vfs_state *state,
    size_t process_slot
);

void vfs_rlimit_copy_process(
    struct vfs_state *state,
    size_t dst_slot,
    size_t src_slot
);

enum vfs_core_error vfs_cred_handle_sync_rlimit(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_prepare_image(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_release_image(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_prepare_descriptors(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_abort_descriptors(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_commit_hidden(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_revert_hidden(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_exec_commit(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_spawn_fork_process(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

bool vfs_node_is_tmpfs(uint64_t node);
uint8_t vfs_tmpfs_node_mount_id(uint64_t node);
bool vfs_tmpfs_node_is_valid(const struct vfs_state *state, uint64_t node);

bool vfs_tmpfs_create_instance(
    struct vfs_state *state,
    uint8_t mount_id,
    uint32_t max_bytes,
    uint32_t root_mode,
    uint8_t *slot_out,
    uint64_t *root_node_out,
    uint32_t *mode_out
);

bool vfs_tmpfs_resize_instance(
    struct vfs_state *state,
    uint8_t fs_slot,
    uint32_t max_bytes
);

void vfs_tmpfs_destroy_instance(struct vfs_state *state, uint8_t fs_slot);

enum vfs_backend_status vfs_tmpfs_call(
    struct vfs_state *state,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);

enum vfs_backend_status vfs_backend_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);

void vfs_mount_init_root(struct vfs_state *state, uint64_t root_node);
uint32_t vfs_mount_flags(const struct vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_readonly(const struct vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_noexec(const struct vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_nosuid(const struct vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_nodev(const struct vfs_state *state, uint8_t mount_id);

bool vfs_mount_find_by_mountpoint(
    const struct vfs_state *state,
    uint8_t mnt_ns,
    uint8_t parent_mount_id,
    uint64_t node,
    uint8_t *child_mount_out
);

bool vfs_mount_is_mountpoint(
    const struct vfs_state *state,
    uint8_t parent_mount_id,
    uint64_t node
);

bool vfs_mount_path_may_cross_dynamic(
    const struct vfs_state *state,
    const uint8_t *path,
    uint32_t path_length
);

void vfs_mount_note_root_rename(struct vfs_state *state);

bool vfs_mount_state_is_valid(const struct vfs_state *state);

size_t vfs_mount_format_proc_mounts(
    const struct vfs_state *state,
    uint8_t mnt_ns,
    char *buf,
    size_t cap
);

void vfs_container_init_process(
    struct vfs_state *state,
    size_t process_slot,
    uint64_t semantic_pid
);

void vfs_container_copy_process(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot,
    uint64_t child_semantic_pid
);

enum vfs_core_error vfs_container_release_process(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
);
void vfs_container_release_net_ns_if_unused(
    struct vfs_state *state,
    uint8_t ns,
    const struct vfs_io *io
);

enum vfs_core_error vfs_container_handle_sync(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_mount_handle_mount(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_mount_handle_umount(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_mount_handle_swapon(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_mount_handle_swapoff(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

/* Stage N13 (ADR-0250): loopback block devices, MCRYPT1 encrypted volumes, secondary MFS v2 mounts. */
bool vfs_blk_open_file_is_blkdev(const struct vfs_open_file *file);
bool vfs_blk_node_is_pinned(const struct vfs_state *state, uint64_t node);
void vfs_blk_probe_virtio_disks(struct vfs_state *state, const struct vfs_io *io);
void vfs_blk_format_part_name(
    const struct vfs_state *state,
    uint8_t part_slot,
    char *out,
    size_t cap
);
bool vfs_blk_resolve_dev_path_ex(
    const struct vfs_state *state,
    const char *path,
    enum vfs_blk_dev_kind *kind_out,
    uint8_t *slot_out
);
bool vfs_blk_resolve_dev_path(
    const struct vfs_state *state,
    const char *path,
    bool *is_crypt_out,
    uint8_t *slot_out
);
uint64_t vfs_blk_dev_size_bytes_ex(
    const struct vfs_state *state,
    enum vfs_blk_dev_kind kind,
    uint8_t slot
);
bool vfs_blk_dev_is_readonly_ex(
    const struct vfs_state *state,
    enum vfs_blk_dev_kind kind,
    uint8_t slot
);
bool vfs_blk_dev_is_busy_for_mount(
    const struct vfs_state *state,
    enum vfs_blk_dev_kind kind,
    uint8_t slot
);
void vfs_blk_dev_set_mounted_ex(
    struct vfs_state *state,
    enum vfs_blk_dev_kind kind,
    uint8_t slot,
    bool mounted
);
uint64_t vfs_blk_dev_size_bytes(
    const struct vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
bool vfs_blk_dev_is_readonly(
    const struct vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
bool vfs_blk_dev_is_mounted(
    const struct vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
void vfs_blk_dev_set_mounted(
    struct vfs_state *state,
    bool is_crypt,
    uint8_t slot,
    bool mounted
);
void vfs_blk_on_open(struct vfs_state *state, uint8_t subkind, uint16_t slot);
void vfs_blk_on_close(struct vfs_state *state, uint8_t subkind, uint16_t slot);
enum vfs_result vfs_blk_read_sectors(
    struct vfs_state *state,
    const struct vfs_io *io,
    enum vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *out_buf
);
enum vfs_result vfs_blk_write_sectors(
    struct vfs_state *state,
    const struct vfs_io *io,
    enum vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *in_buf
);
enum vfs_result vfs_blk_read_block_ex(
    struct vfs_state *state,
    const struct vfs_io *io,
    enum vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[BLK_CRYPT_BLOCK_SIZE]
);
enum vfs_result vfs_blk_write_block_ex(
    struct vfs_state *state,
    const struct vfs_io *io,
    enum vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[BLK_CRYPT_BLOCK_SIZE]
);
enum vfs_result vfs_blk_sync_dev_ex(
    struct vfs_state *state,
    const struct vfs_io *io,
    enum vfs_blk_dev_kind kind,
    uint8_t slot
);
enum vfs_result vfs_blk_read_block(
    struct vfs_state *state,
    const struct vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[BLK_CRYPT_BLOCK_SIZE]
);
enum vfs_result vfs_blk_write_block(
    struct vfs_state *state,
    const struct vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[BLK_CRYPT_BLOCK_SIZE]
);
enum vfs_result vfs_blk_sync_dev(
    struct vfs_state *state,
    const struct vfs_io *io,
    bool is_crypt,
    uint8_t slot
);
enum vfs_core_error vfs_blk_handle_rw(
    struct vfs_state *state,
    struct vfs_open_file *file,
    bool is_write,
    bool use_explicit_offset,
    uint64_t explicit_offset,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
enum vfs_core_error vfs_blk_handle_blkctl(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
size_t vfs_blk_format_proc_blk(
    const struct vfs_state *state,
    char *buf,
    size_t cap
);
enum vfs_core_error vfs_blk_quiesce_all(
    struct vfs_state *state,
    const struct vfs_io *io
);
bool vfs_blk_quiesce_unmounted(
    struct vfs_state *state,
    const struct vfs_io *io
);
bool vfs_blk_mount_has_pinned(const struct vfs_state *state, uint8_t mount_id);
bool vfs_blk_state_is_valid(const struct vfs_state *state);

bool vfs_mfs_blk_node_is_valid(const struct vfs_state *state, uint64_t node);
enum vfs_result vfs_mfs_blk_mount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t mount_id,
    enum vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum vfs_result vfs_mfs_blk_set_readonly(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum vfs_result vfs_mfs_blk_unmount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot
);
enum vfs_backend_status vfs_mfs_blk_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);

#if MICROS_VFS_BUILTIN_SECONDARY_FS
bool vfs_node_is_9p(const struct vfs_state *state, uint64_t node);
bool vfs_9p_node_is_valid(const struct vfs_state *state, uint64_t node);
enum vfs_result vfs_9p_mount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t mount_id,
    const char *tag,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum vfs_result vfs_9p_set_readonly(
    struct vfs_state *state,
    uint8_t vol_slot,
    bool readonly
);
enum vfs_result vfs_9p_unmount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot
);
enum vfs_result vfs_9p_fsync(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node
);
enum vfs_backend_status vfs_9p_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);

bool vfs_node_is_vfat(const struct vfs_state *state, uint64_t node);
bool vfs_vfat_node_is_valid(const struct vfs_state *state, uint64_t node);
enum vfs_result vfs_vfat_mount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t mount_id,
    enum vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum vfs_result vfs_vfat_set_readonly(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum vfs_result vfs_vfat_unmount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot
);
enum vfs_result vfs_vfat_fsync(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node
);
enum vfs_backend_status vfs_vfat_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);

bool vfs_ext2_node_is_valid(const struct vfs_state *state, uint64_t node);
enum vfs_result vfs_ext2_mount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t mount_id,
    enum vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum vfs_result vfs_ext2_set_readonly(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum vfs_result vfs_ext2_unmount(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint8_t vol_slot
);
enum vfs_result vfs_ext2_fsync(
    struct vfs_state *state,
    const struct vfs_io *io,
    uint64_t node
);
enum vfs_backend_status vfs_ext2_call(
    struct vfs_state *state,
    const struct vfs_io *io,
    const struct vfs_ramfs_request *req,
    struct vfs_ramfs_response *resp
);
#else
static inline bool vfs_node_is_9p(const struct vfs_state *state, uint64_t node)
{
    (void)state;
    (void)node;
    return false;
}
static inline bool vfs_node_is_vfat(const struct vfs_state *state, uint64_t node)
{
    (void)state;
    (void)node;
    return false;
}
#endif

#endif
