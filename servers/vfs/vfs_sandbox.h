#ifndef MICROS_SERVERS_VFS_SANDBOX_H
#define MICROS_SERVERS_VFS_SANDBOX_H

#include "servers/vfs/vfs_core.h"

#define VFS_ACTIVE_SB_SKIP_UNVEIL     UINT8_C(0x01)
#define VFS_ACTIVE_SB_REQUIRE_TMPPATH UINT8_C(0x02)
#define VFS_ACTIVE_SB_SKIP_FOR_PARENT UINT8_C(0x04)
#define VFS_ACTIVE_SB_REQUIRE_VMINFO  UINT8_C(0x08)

void vfs_sandbox_init_process(struct vfs_state *state, size_t process_slot);
void vfs_sandbox_clear_process(struct vfs_state *state, size_t process_slot);
bool vfs_sandbox_can_fork(const struct vfs_state *state, size_t parent_slot);
void vfs_sandbox_fork_process(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot
);
void vfs_sandbox_on_exec(
    struct vfs_state *state,
    size_t process_slot,
    bool ldso_bootstrap
);
bool vfs_sandbox_copy_for_spawn(
    struct vfs_state *state,
    size_t child_slot,
    size_t parent_slot,
    bool ldso_bootstrap
);
bool vfs_sandbox_blocks_setid(const struct vfs_state *state, size_t process_slot);
bool vfs_sandbox_unveil_is_active(const struct vfs_state *state, size_t process_slot);
bool vfs_sandbox_validate_state(const struct vfs_state *state);

enum vfs_result vfs_sandbox_trigger_pledge_violation(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io
);

bool vfs_sandbox_check_request(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

bool vfs_sandbox_check_virtual_path(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const uint8_t *path,
    uint32_t path_length,
    uint8_t required_perms,
    const struct vfs_io *io,
    enum vfs_result *result_out
);

bool vfs_sandbox_check_sendto(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t domain,
    uint8_t sock_type,
    uint16_t dest_family,
    const struct vfs_io *io,
    enum vfs_result *result_out
);

bool vfs_sandbox_lookup_dir_entry(
    const struct vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    uint64_t node,
    uint8_t *perms_out
);

bool vfs_sandbox_lookup_parent_name_entry(
    const struct vfs_state *state,
    size_t process_slot,
    uint8_t parent_mount_id,
    uint64_t parent_node,
    const char *name,
    size_t name_len,
    uint8_t *perms_out
);

enum vfs_core_error vfs_sandbox_handle_sync(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_sandbox_handle_unveil(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

/* Implemented in vfs_namespace_walk.c: checks unveil + tmppath on a resolved real node/parent. */
enum vfs_core_error vfs_namespace_check_unveil_node(
    struct vfs_state *state,
    size_t process_slot,
    uint8_t mount_id,
    uint64_t node,
    bool is_dir,
    bool has_parent,
    uint8_t parent_mount_id,
    uint64_t parent_node,
    const char *final_name,
    size_t final_len,
    uint8_t required_perms,
    bool use_backend_page,
    const struct vfs_io *io,
    enum vfs_result *result_out
);

#endif
