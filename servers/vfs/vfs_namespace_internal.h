#ifndef MICROS_SERVERS_VFS_VFS_NAMESPACE_INTERNAL_H
#define MICROS_SERVERS_VFS_VFS_NAMESPACE_INTERNAL_H

#include "servers/vfs/vfs_internal.h"

/* Single-threaded VFS top-level namespace handler scratch buffers owned by vfs_namespace.c. */
extern uint8_t vfs_ns_name_buf0[MICROS_VFS_NAME_MAX + 1];
extern uint8_t vfs_ns_name_buf1[MICROS_VFS_SYMLINK_MAX + 1];

struct vfs_lookup_parent {
    bool valid;
    uint32_t mode;
    uint32_t uid;
};

enum extract_component_status {
    EXTRACT_COMPONENT_OK = 0,
    EXTRACT_COMPONENT_ROOT_ONLY,
    EXTRACT_COMPONENT_TRAILING_SLASH,
    EXTRACT_COMPONENT_TOO_LONG,
};

/* Path-walk and lookup helpers owned by vfs_namespace_walk.c. */
enum micros_vfs_core_error vfs_ns_readlink_backend(
    struct micros_vfs_state *state,
    uint64_t node,
    uint8_t *buffer,
    uint32_t capacity,
    bool use_backend_page,
    const struct micros_vfs_io *io,
    uint32_t *copied_out,
    enum micros_vfs_result *result
);
enum micros_vfs_core_error vfs_ns_ramfs_lookup_raw(
    struct micros_vfs_state *state,
    uint64_t start_node,
    uint64_t root_node,
    uint8_t *path,
    uint32_t path_length,
    bool lookup_final_symlink,
    bool use_backend_page,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    bool *hit_symlink
);
bool vfs_ns_dir_is_sticky_world_writable(uint32_t mode);
enum micros_vfs_core_error vfs_ns_lookup_path_resolved(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint32_t *resolved_path_length,
    struct vfs_lookup_parent *parent_out,
    uint8_t *mount_id_out
);
enum micros_vfs_core_error vfs_ns_lookup_parent_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    bool *used_dirfd_search_out,
    uint8_t *mount_id_out
);
enum micros_vfs_core_error vfs_ns_lookup_path_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result,
    uint8_t *mount_id_out
);
enum micros_vfs_core_error vfs_ns_lookup_path(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_process_record *process,
    bool lookup_final_symlink,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
);

/* Shared creation/component helpers owned by vfs_namespace.c. */
enum extract_component_status vfs_ns_extract_final_component(
    struct micros_vfs_state *state,
    size_t path_length,
    bool strip_trailing_separators,
    uint8_t *name,
    size_t *name_length,
    size_t *parent_length
);
bool vfs_ns_create_name_is_valid(
    const uint8_t *name,
    size_t name_length
);
enum micros_vfs_core_error vfs_ns_call_create(
    struct micros_vfs_state *state,
    enum micros_vfs_ramfs_operation operation,
    uint64_t parent,
    const uint8_t *name,
    size_t name_length,
    uint32_t mode,
    uint32_t uid,
    uint32_t gid,
    const struct micros_vfs_io *io,
    struct micros_vfs_ramfs_response *response,
    enum micros_vfs_result *result
);
enum micros_vfs_core_error vfs_ns_prepare_mkdir_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_ns_require_missing_mkdir_target(
    struct micros_vfs_state *state,
    struct micros_vfs_process_record *process,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    enum micros_vfs_result *result,
    struct micros_vfs_result_action *action
);

#endif
