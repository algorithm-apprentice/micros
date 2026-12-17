#ifndef MICROS_SERVERS_VFS_INTERNAL_H
#define MICROS_SERVERS_VFS_INTERNAL_H

#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_sandbox.h"
#include "micros/mfs.h"

#define MICROS_VFS_RAMFS_ROOT_NODE \
    UINT64_C(0x0000000100000000)

void vfs_zero_bytes(void *storage, size_t size);

void vfs_copy_bytes(
    void *restrict destination,
    const void *restrict source,
    size_t size
);

bool vfs_bytes_are_zero(
    const void *storage,
    size_t size
);

bool vfs_endpoint_is_canonical(
    micros_endpoint_t endpoint
);

size_t vfs_endpoint_slot(
    micros_endpoint_t endpoint
);

bool vfs_state_header_is_valid(
    const struct micros_vfs_state *state
);

bool vfs_ramfs_handle_is_canonical(uint64_t node);
bool vfs_filesystem_node_is_valid(const struct micros_vfs_state *state, uint64_t node);

uint64_t vfs_file_size_limit(const struct micros_vfs_state *state);
uint64_t vfs_node_file_size_limit(const struct micros_vfs_state *state, uint64_t node);
uint64_t vfs_directory_end(const struct micros_vfs_state *state);
uint64_t vfs_node_directory_end(const struct micros_vfs_state *state, uint64_t node);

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
    const struct micros_vfs_ramfs_response *response
);

void vfs_prepare_result(
    const struct micros_vfs_request *request,
    enum micros_vfs_result result,
    struct micros_vfs_result_action *action
);

void vfs_prepare_control_result(
    const struct micros_vfs_control_request *request,
    enum micros_vfs_control_result result,
    struct micros_vfs_control_result_action *action
);

size_t vfs_descriptor_user_count(
    const struct micros_vfs_state *state,
    size_t open_file_slot
);

size_t vfs_vnode_user_count(
    const struct micros_vfs_state *state,
    size_t vnode_slot
);

bool vfs_find_process(
    const struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    size_t *process_slot
);

bool vfs_find_free_open_files(
    const struct micros_vfs_state *state,
    size_t required,
    size_t *slots
);

enum micros_vfs_core_error vfs_putnode(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node,
    uint32_t count
);

enum micros_vfs_core_error vfs_release_vnode_reference(
    struct micros_vfs_state *state,
    size_t vnode_slot,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_release_open_file_reference(
    struct micros_vfs_state *state,
    size_t open_file_slot,
    const struct micros_vfs_io *io
);

bool vfs_find_free_descriptor(
    const struct micros_vfs_state *state,
    size_t process_slot,
    size_t min_descriptor,
    size_t *descriptor
);

enum micros_vfs_core_error vfs_close_descriptor(
    struct micros_vfs_state *state, size_t process_slot, uint32_t descriptor,
    const struct micros_vfs_io *io
);

bool vfs_find_free_vnode(
    const struct micros_vfs_state *state,
    size_t *vnode_slot
);

size_t vfs_free_vnode_count(
    const struct micros_vfs_state *state
);

bool vfs_find_vnode_by_node(
    const struct micros_vfs_state *state,
    uint64_t node,
    size_t *vnode_slot
);

enum micros_vfs_result vfs_resolve_descriptor(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint32_t descriptor,
    size_t *open_file_slot,
    struct micros_vfs_open_file **open_file
);

enum micros_vfs_core_error vfs_create_backend_grant(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    micros_endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    micros_grant_t *grant,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_revoke_backend_grant(
    const struct micros_vfs_io *io,
    micros_grant_t grant
);

enum micros_vfs_core_error vfs_copy_application_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_validate_application_range(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    uint32_t permission,
    enum micros_vfs_result *result
);

bool vfs_namespace_response_node_is_valid(
    const struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *response
);

enum micros_vfs_core_error vfs_namespace_integrate_vnode(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_response *response,
    size_t reserved_vnode_slot,
    const struct micros_vfs_io *io,
    size_t *vnode_slot
);

enum micros_vfs_core_error vfs_namespace_handle_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

bool vfs_console_path_is_selected(const uint8_t *path, uint32_t length);

bool vfs_pty_path_is_selected(const uint8_t *path, uint32_t length);
bool vfs_ctty_path_is_selected(const uint8_t *path, uint32_t length);
bool vfs_process_is_chrooted(
    const struct micros_vfs_state *state,
    size_t process_slot
);
bool vfs_console_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_pty_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_ctty_path_selected_for(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_path_is_selected(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_path_is_dir(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const uint8_t *path,
    uint32_t length
);
bool vfs_virtual_canonicalize_path(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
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
    char leaf[MICROS_VFS_UNVEIL_NAME_CAP];
    size_t leaf_len;
};

enum micros_vfs_core_error vfs_namespace_lookup_for_unveil(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out,
    struct vfs_unveil_lookup_target *target_out
);
bool vfs_virtual_open_file_is_dir(const struct micros_vfs_open_file *file);
bool vfs_virtual_file_is_valid(const struct micros_vfs_open_file *file);
void vfs_virtual_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
);
void vfs_virtual_path_metadata(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
void vfs_virtual_fstat(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *file,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_virtual_readlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_result vfs_virtual_seek(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_virtual_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
uint16_t vfs_pty_for_session(const struct micros_vfs_state *state, uint64_t session);
bool vfs_has_console(const struct micros_vfs_state *state, const struct micros_vfs_process_record *process);
bool vfs_is_background_tty(
    const struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file
);
bool vfs_park_bg_job(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, bool is_ttou, const struct micros_vfs_io *io,
    enum micros_vfs_result *immediate_result
);
bool vfs_pty_post_signal(struct micros_vfs_pty *pair, uint8_t signal_event, const struct micros_vfs_io *io);
enum micros_vfs_core_error vfs_pty_detach_session(
    struct micros_vfs_pty *pair, const struct micros_vfs_io *io, bool manager_closed
);
enum micros_vfs_core_error vfs_pty_job(
    struct micros_vfs_state *state, const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);
bool vfs_kind_is_pty(enum micros_vfs_object_kind kind);
bool vfs_pty_state_is_valid(const struct micros_vfs_state *state);
bool vfs_pty_file_is_valid(const struct micros_vfs_state *state, const struct micros_vfs_open_file *file);

void vfs_pty_open(
    struct micros_vfs_state *state, size_t process_slot, size_t descriptor, size_t file_slot,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
);
void vfs_pty_path_metadata(
    const struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
);
void vfs_pty_fstat(
    const struct micros_vfs_state *state, const struct micros_vfs_open_file *file,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_pty_ioctl(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_pty_transfer(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, bool allow_bg,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_pty_release(
    struct micros_vfs_state *state, const struct micros_vfs_open_file *file, const struct micros_vfs_io *io
);
enum micros_vfs_core_error vfs_pty_cancel(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io, bool interrupted
);
enum micros_vfs_core_error vfs_pty_wake(
    struct micros_vfs_state *state, uint16_t pair, const struct micros_vfs_io *io
);

void vfs_console_open(
    struct micros_vfs_state *state, size_t process_slot, size_t descriptor, size_t open_file_slot,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_copy_tty_control_buffer(
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    enum micros_vfs_client_direction direction, void *buffer, size_t size, struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_tty_handle_ioctl(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, bool allow_bg, struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_console_call(
    const struct micros_vfs_io *io, const struct micros_vfs_tty_request *request,
    struct micros_vfs_tty_response *response
);


enum micros_vfs_core_error vfs_io_handle_map_io(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_release_process_map_pins(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_namespace_handle_mkdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_chdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_chroot(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_stat(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_symlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_readlink(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_unlink_or_rmdir(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_rename(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_link(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_truncate(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_mkfifo(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_truncate_node(
    struct micros_vfs_state *state,
    uint64_t node,
    uint64_t new_size,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_write_core(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_query_statvfs(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool synthetic_dev,
    uint8_t mount_id,
    struct micros_vfs_statvfs *out,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_handle_statvfs(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_namespace_handle_quiesce(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_descriptor_handle_request(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_descriptor_handle_pipe(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_pipe_handle_fifo_open(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t vnode_slot,
    uint8_t mount_id,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_pipe_handle_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_pipe_release_end(
    struct micros_vfs_state *state,
    size_t pipe_slot,
    uint32_t access,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_pipe_cancel_wait(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io,
    uint16_t *reference
);

enum micros_vfs_core_error vfs_pipe_wake(
    struct micros_vfs_state *state, uint16_t reference, const struct micros_vfs_io *io
);

bool vfs_pipe_state_is_valid(const struct micros_vfs_state *state);
/* Complete VFS state validation is diagnostic-only (micros_vfs_state_validate). */

enum micros_vfs_core_error vfs_namespace_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

size_t vfs_vnode_hash_bucket(uint64_t node);
void vfs_vnode_hash_insert(struct micros_vfs_state *state, size_t vnode_slot);
void vfs_vnode_hash_remove(struct micros_vfs_state *state, size_t vnode_slot);

enum micros_vfs_core_error vfs_io_handle_close(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_io_handle_regular_read(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_io_handle_regular_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_io_handle_getdents(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_io_handle_transfer(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_flock_handle(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_flock_release_process_vnode(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint16_t vnode,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_flock_release_ofd(
    struct micros_vfs_state *state,
    uint16_t open_file_ref,
    uint16_t vnode,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_flock_cancel_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io,
    bool notify_interrupted
);

static inline uint8_t vfs_open_flags_to_fd_flags(uint32_t open_flags)
{
    return (uint8_t)(
        ((open_flags & MICROS_VFS_OPEN_CLOEXEC) != 0 ? MICROS_VFS_FD_CLOEXEC : 0U)
        | ((open_flags & MICROS_VFS_OPEN_CLOFORK) != 0 ? MICROS_VFS_FD_CLOFORK : 0U)
    );
}

bool vfs_flock_state_is_valid(const struct micros_vfs_state *state);

enum micros_vfs_core_error vfs_poll_handle(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_poll_wake(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_poll_cancel_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io,
    bool notify_interrupted
);

bool vfs_poll_state_is_valid(const struct micros_vfs_state *state);

enum micros_vfs_core_error vfs_namespace_create_socket_node(
    struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct micros_vfs_io *io,
    uint64_t *node_out,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_lookup_socket_node(
    struct micros_vfs_state *state,
    size_t process_slot,
    const uint8_t *path,
    uint32_t path_len,
    const struct micros_vfs_io *io,
    uint64_t *node_out,
    enum micros_vfs_result *result
);

bool vfs_net_ctl_parse(
    const char *buf,
    size_t len,
    struct micros_net_config_req *out
);

bool vfs_perf_ctl_parse(
    const char *buf,
    size_t len,
    struct micros_perf_control_req *req_out,
    uint64_t *target_pid_out
);

void vfs_virtual_release(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *slot_ptr,
    const struct micros_vfs_open_file *closing
);

enum micros_vfs_core_error vfs_socket_handle(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_socket_handle_rw(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_socket_handle_send(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_socket_handle_recv(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_socket_release(
    struct micros_vfs_state *state,
    size_t socket_slot,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_socket_cancel_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io,
    bool notify_interrupted
);

enum micros_vfs_core_error vfs_socket_wake(
    struct micros_vfs_state *state,
    uint16_t socket_ref,
    const struct micros_vfs_io *io
);

void vfs_socket_poll_masks(
    const struct micros_vfs_state *state,
    uint16_t socket_ref,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
);

void vfs_socket_enqueue_waiter(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint16_t socket_ref,
    bool is_tx,
    const struct micros_vfs_socket_waiter *waiter
);

void vfs_socket_unlink_waiter(
    struct micros_vfs_state *state,
    size_t process_slot
);

bool vfs_socket_find_unix_bound(
    const struct micros_vfs_state *state,
    uint64_t node,
    uint16_t *socket_ref
);

void vfs_socket_fill_addr_wire(
    const struct micros_vfs_socket *sock,
    bool peer_addr,
    struct micros_vfs_socket_addr_wire *out
);

bool vfs_socket_state_is_valid(const struct micros_vfs_state *state);

/* Optional NET server socket delegation (servers/vfs/vfs_net.c) */
bool vfs_net_is_active(
    const struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);
enum micros_vfs_core_error vfs_net_handle_create(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_net_handle_socket(
    struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    struct micros_vfs_socket *sock,
    uint16_t sock_ref,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_net_handle_rw(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    struct micros_vfs_socket *sock,
    uint16_t sock_ref,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
void vfs_net_release_socket(
    struct micros_vfs_state *state,
    struct micros_vfs_socket *sock,
    const struct micros_vfs_io *io
);
void vfs_net_poll_masks(
    const struct micros_vfs_socket *sock,
    bool want_in,
    bool want_out,
    bool *got_in,
    bool *got_out,
    bool *got_hup,
    bool *got_err
);
void vfs_net_refresh_poll_masks(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);
enum micros_vfs_core_error vfs_net_on_notification(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_console_handle_read(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *immediate_result,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_console_handle_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    size_t open_file_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    bool allow_bg,
    enum micros_vfs_result *immediate_result
);

enum micros_vfs_core_error vfs_console_cleanup_pending_operation(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    bool *debt
);

enum micros_vfs_core_error vfs_console_cancel_or_collect(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    bool *debt,
    struct micros_vfs_tty_response *completion
);

enum micros_vfs_core_error vfs_console_handle_notification(
    struct micros_vfs_state *state,
    uint64_t events,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum micros_vfs_core_error vfs_console_begin_test_drain(
    struct micros_vfs_state *state,
    uint64_t reply_token,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
#endif

enum micros_vfs_core_error vfs_process_attach_console(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint16_t root_vnode,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error vfs_process_share_descriptor(
    struct micros_vfs_state *state,
    micros_endpoint_t source_endpoint,
    uint32_t source_descriptor,
    micros_endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error vfs_process_detach(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error vfs_process_exit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_process_interrupt(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_process_check_tty(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_process_sync_job_state(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_process_pop_bg_ttin(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

bool vfs_cred_in_group(
    const struct micros_vfs_process_record *proc,
    uint32_t gid,
    bool use_real_ids
);

bool vfs_cred_check_permission(
    const struct micros_vfs_process_record *proc,
    uint32_t node_mode,
    uint32_t node_uid,
    uint32_t node_gid,
    uint32_t want_rwx,
    bool use_real_ids
);

bool vfs_cred_sticky_allows_delete(
    const struct micros_vfs_process_record *proc,
    uint32_t dir_mode,
    uint32_t dir_uid,
    uint32_t target_uid
);

void vfs_cred_apply_create_attrs(
    const struct micros_vfs_process_record *proc,
    uint32_t parent_mode,
    uint32_t parent_gid,
    bool is_dir,
    uint32_t req_mode,
    uint32_t *out_mode,
    uint32_t *out_uid,
    uint32_t *out_gid
);

void vfs_cred_copy_process(
    struct micros_vfs_process_record *dst,
    const struct micros_vfs_process_record *src
);

enum micros_vfs_core_error vfs_namespace_query_stat_meta(
    struct micros_vfs_state *state,
    uint64_t node,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *meta_out,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_write_stat_info(
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action,
    uint32_t nlink,
    uint64_t atime_ns,
    uint64_t mtime_ns,
    uint64_t ctime_ns,
    uint32_t dev
);

enum micros_vfs_core_error vfs_namespace_lookup_path_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out
);

enum micros_vfs_core_error vfs_namespace_lookup_mount_target(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out,
    bool *crossed_symlink_out
);

enum micros_vfs_core_error vfs_namespace_lookup_path_at(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool has_dirfd,
    uint32_t dirfd,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_lookup_path_checked(
    struct micros_vfs_state *state,
    const struct micros_vfs_process_record *process,
    const uint8_t *path,
    uint32_t path_length,
    bool use_real_ids,
    bool lookup_final_symlink,
    uint8_t *scratch,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_namespace_lookup_child(
    struct micros_vfs_state *state,
    uint64_t parent_node,
    uint64_t root_node,
    const uint8_t *name,
    size_t name_length,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
);

enum micros_vfs_core_error vfs_cred_handle_umask(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_chmod(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_chown(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_access(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_utimens(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_cred_handle_sync_clock(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

void vfs_rlimit_init_defaults(
    struct micros_vfs_state *state,
    size_t process_slot
);

void vfs_rlimit_copy_process(
    struct micros_vfs_state *state,
    size_t dst_slot,
    size_t src_slot
);

enum micros_vfs_core_error vfs_cred_handle_sync_rlimit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_prepare_image(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_release_image(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_prepare_descriptors(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_abort_descriptors(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_commit_hidden(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_revert_hidden(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_exec_commit(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_spawn_fork_process(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
);

bool vfs_node_is_tmpfs(uint64_t node);
uint8_t vfs_tmpfs_node_mount_id(uint64_t node);
bool vfs_tmpfs_node_is_valid(const struct micros_vfs_state *state, uint64_t node);

bool vfs_tmpfs_create_instance(
    struct micros_vfs_state *state,
    uint8_t mount_id,
    uint32_t max_bytes,
    uint32_t root_mode,
    uint8_t *slot_out,
    uint64_t *root_node_out,
    uint32_t *mode_out
);

bool vfs_tmpfs_resize_instance(
    struct micros_vfs_state *state,
    uint8_t fs_slot,
    uint32_t max_bytes
);

void vfs_tmpfs_destroy_instance(struct micros_vfs_state *state, uint8_t fs_slot);

enum micros_vfs_backend_status vfs_tmpfs_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

enum micros_vfs_backend_status vfs_backend_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

void vfs_mount_init_root(struct micros_vfs_state *state, uint64_t root_node);
uint32_t vfs_mount_flags(const struct micros_vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_readonly(const struct micros_vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_noexec(const struct micros_vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_nosuid(const struct micros_vfs_state *state, uint8_t mount_id);
bool vfs_mount_is_nodev(const struct micros_vfs_state *state, uint8_t mount_id);

bool vfs_mount_find_by_mountpoint(
    const struct micros_vfs_state *state,
    uint8_t mnt_ns,
    uint8_t parent_mount_id,
    uint64_t node,
    uint8_t *child_mount_out
);

bool vfs_mount_is_mountpoint(
    const struct micros_vfs_state *state,
    uint8_t parent_mount_id,
    uint64_t node
);

bool vfs_mount_path_may_cross_dynamic(
    const struct micros_vfs_state *state,
    const uint8_t *path,
    uint32_t path_length
);

void vfs_mount_note_root_rename(struct micros_vfs_state *state);

bool vfs_mount_state_is_valid(const struct micros_vfs_state *state);

size_t vfs_mount_format_proc_mounts(
    const struct micros_vfs_state *state,
    uint8_t mnt_ns,
    char *buf,
    size_t cap
);

void vfs_container_init_process(
    struct micros_vfs_state *state,
    size_t process_slot,
    uint64_t semantic_pid
);

void vfs_container_copy_process(
    struct micros_vfs_state *state,
    size_t child_slot,
    size_t parent_slot,
    uint64_t child_semantic_pid
);

enum micros_vfs_core_error vfs_container_release_process(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_io *io
);
void vfs_container_release_net_ns_if_unused(
    struct micros_vfs_state *state,
    uint8_t ns,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error vfs_container_handle_sync(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error vfs_mount_handle_mount(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_mount_handle_umount(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_mount_handle_swapon(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_mount_handle_swapoff(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

/* Stage N13 (ADR-0250): loopback block devices, MCRYPT1 encrypted volumes, secondary MFS v2 mounts. */
bool vfs_blk_open_file_is_blkdev(const struct micros_vfs_open_file *file);
bool vfs_blk_node_is_pinned(const struct micros_vfs_state *state, uint64_t node);
void vfs_blk_probe_virtio_disks(struct micros_vfs_state *state, const struct micros_vfs_io *io);
void vfs_blk_format_part_name(
    const struct micros_vfs_state *state,
    uint8_t part_slot,
    char *out,
    size_t cap
);
bool vfs_blk_resolve_dev_path_ex(
    const struct micros_vfs_state *state,
    const char *path,
    enum micros_vfs_blk_dev_kind *kind_out,
    uint8_t *slot_out
);
bool vfs_blk_resolve_dev_path(
    const struct micros_vfs_state *state,
    const char *path,
    bool *is_crypt_out,
    uint8_t *slot_out
);
uint64_t vfs_blk_dev_size_bytes_ex(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
);
bool vfs_blk_dev_is_readonly_ex(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
);
bool vfs_blk_dev_is_busy_for_mount(
    const struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
);
void vfs_blk_dev_set_mounted_ex(
    struct micros_vfs_state *state,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    bool mounted
);
uint64_t vfs_blk_dev_size_bytes(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
bool vfs_blk_dev_is_readonly(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
bool vfs_blk_dev_is_mounted(
    const struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot
);
void vfs_blk_dev_set_mounted(
    struct micros_vfs_state *state,
    bool is_crypt,
    uint8_t slot,
    bool mounted
);
void vfs_blk_on_open(struct micros_vfs_state *state, uint8_t subkind, uint16_t slot);
void vfs_blk_on_close(struct micros_vfs_state *state, uint8_t subkind, uint16_t slot);
enum micros_vfs_result vfs_blk_read_sectors(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *out_buf
);
enum micros_vfs_result vfs_blk_write_sectors(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *in_buf
);
enum micros_vfs_result vfs_blk_read_block_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
);
enum micros_vfs_result vfs_blk_write_block_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
);
enum micros_vfs_result vfs_blk_sync_dev_ex(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    enum micros_vfs_blk_dev_kind kind,
    uint8_t slot
);
enum micros_vfs_result vfs_blk_read_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    uint8_t out_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
);
enum micros_vfs_result vfs_blk_write_block(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot,
    uint64_t block_index,
    const uint8_t in_block[MICROS_BLK_CRYPT_BLOCK_SIZE]
);
enum micros_vfs_result vfs_blk_sync_dev(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    bool is_crypt,
    uint8_t slot
);
enum micros_vfs_core_error vfs_blk_handle_rw(
    struct micros_vfs_state *state,
    struct micros_vfs_open_file *file,
    bool is_write,
    bool use_explicit_offset,
    uint64_t explicit_offset,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_blk_handle_blkctl(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
size_t vfs_blk_format_proc_blk(
    const struct micros_vfs_state *state,
    char *buf,
    size_t cap
);
enum micros_vfs_core_error vfs_blk_quiesce_all(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);
bool vfs_blk_quiesce_unmounted(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);
bool vfs_blk_mount_has_pinned(const struct micros_vfs_state *state, uint8_t mount_id);
bool vfs_blk_state_is_valid(const struct micros_vfs_state *state);

bool vfs_mfs_blk_node_is_valid(const struct micros_vfs_state *state, uint64_t node);
enum micros_vfs_result vfs_mfs_blk_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    enum micros_vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum micros_vfs_result vfs_mfs_blk_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum micros_vfs_result vfs_mfs_blk_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
);
enum micros_vfs_backend_status vfs_mfs_blk_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

bool vfs_node_is_9p(const struct micros_vfs_state *state, uint64_t node);
bool vfs_9p_node_is_valid(const struct micros_vfs_state *state, uint64_t node);
enum micros_vfs_result vfs_9p_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    const char *tag,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum micros_vfs_result vfs_9p_set_readonly(
    struct micros_vfs_state *state,
    uint8_t vol_slot,
    bool readonly
);
enum micros_vfs_result vfs_9p_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
);
enum micros_vfs_result vfs_9p_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
);
enum micros_vfs_backend_status vfs_9p_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

bool vfs_node_is_vfat(const struct micros_vfs_state *state, uint64_t node);
bool vfs_vfat_node_is_valid(const struct micros_vfs_state *state, uint64_t node);
enum micros_vfs_result vfs_vfat_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    enum micros_vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum micros_vfs_result vfs_vfat_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum micros_vfs_result vfs_vfat_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
);
enum micros_vfs_result vfs_vfat_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
);
enum micros_vfs_backend_status vfs_vfat_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

bool vfs_ext2_node_is_valid(const struct micros_vfs_state *state, uint64_t node);
enum micros_vfs_result vfs_ext2_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t mount_id,
    enum micros_vfs_blk_dev_kind dev_kind,
    uint8_t dev_slot,
    bool readonly,
    uint8_t *vol_slot_out,
    uint64_t *root_node_out,
    uint32_t *root_mode_out,
    uint64_t *root_owner_out
);
enum micros_vfs_result vfs_ext2_set_readonly(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot,
    bool readonly
);
enum micros_vfs_result vfs_ext2_unmount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint8_t vol_slot
);
enum micros_vfs_result vfs_ext2_fsync(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    uint64_t node
);
enum micros_vfs_backend_status vfs_ext2_call(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io,
    const struct micros_vfs_ramfs_request *req,
    struct micros_vfs_ramfs_response *resp
);

#endif
