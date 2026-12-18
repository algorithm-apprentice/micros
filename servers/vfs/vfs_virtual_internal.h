#ifndef MICROS_SERVERS_VFS_VFS_VIRTUAL_INTERNAL_H
#define MICROS_SERVERS_VFS_VFS_VIRTUAL_INTERNAL_H

#include "servers/vfs/vfs_internal.h"
#include "servers/vfs/vfs_sandbox.h"

#include "lib/vfs/vfs_protocol.h"

enum {
    VFS_VIRTUAL_TEXT_CAP = 12288,
    VFS_PERF_PENDING_CAP = 4096,
    VFS_VIRTUAL_CHUNK_CAP = 256,
};

union vfs_virtual_snap_scratch {
    struct micros_net_info_snapshot info;
    struct micros_net_route_snapshot routes;
    struct micros_net_route6_snapshot routes6;
    struct micros_net_fw_snapshot fw;
    struct micros_net_conntrack_snapshot ct;
    struct micros_net_wg_snapshot wg;
    struct micros_net_netns_snapshot netns;
    struct micros_net_nat_snapshot nat;
    struct micros_net_bridge_snapshot bridge;
    struct micros_net_config_req cfg;
    struct micros_perf_snapshot perf;
    struct micros_perf_sample_batch perf_batch;
    struct micros_perf_control_req perf_ctl;
    struct micros_vm_stats_snapshot vm_stats;
    struct micros_vm_maps_snapshot vm_maps;
    struct micros_lockstat_snapshot lockstat;
    struct micros_platform_snapshot platform;
};

/* Single shared scratch union owned by vfs_virtual.c (keeps 4 KiB stack bounded). */
extern union vfs_virtual_snap_scratch vfs_net_snap_scratch;
#define vfs_net_info_scratch (vfs_net_snap_scratch.info)

/* Shared formatting and process-lookup helpers owned by vfs_virtual.c. */
size_t vfs_virt_append_str(char *dst, size_t cap, size_t pos, const char *s);
size_t vfs_virt_append_u64(char *dst, size_t cap, size_t pos, uint64_t val);
size_t vfs_virt_append_octal(char *dst, size_t cap, size_t pos, uint32_t val);
size_t vfs_virt_append_hex32(char *dst, size_t cap, size_t pos, uint32_t val);
size_t vfs_virt_append_hex64(char *dst, size_t cap, size_t pos, uint64_t val);
size_t vfs_virt_append_hex_addr(char *dst, size_t cap, size_t pos, uint64_t val);
const struct micros_vfs_process_record *vfs_virt_lookup_live_proc_by_endpoint(
    const struct micros_vfs_state *state,
    micros_endpoint_t ep,
    size_t *slot_out
);
uint64_t vfs_virt_visible_pid_for_caller(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    size_t target_slot
);
bool vfs_virt_find_process_by_pid(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    uint64_t pid,
    micros_endpoint_t *ep_out
);
uint64_t vfs_virt_query_monotonic_ticks(const struct micros_vfs_io *io);

/* procfs net formatters and control writer owned by vfs_proc_net.c. */
size_t vfs_proc_net_format(
    uint16_t special,
    uint8_t caller_ns,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
);
enum micros_vfs_core_error vfs_proc_net_handle_ctl_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

/* procfs system, perf, platform, sysctl, and per-PID handlers owned by vfs_proc_sys.c. */
bool vfs_proc_sys_perf_try_acquire_slot(
    const struct micros_vfs_state *state,
    struct micros_vfs_open_file *slot_ptr
);
void vfs_proc_sys_perf_release_slot(const struct micros_vfs_open_file *slot_ptr);
size_t vfs_proc_sys_format_file(
    const struct micros_vfs_state *state,
    size_t caller_slot,
    uint8_t subkind,
    uint16_t special,
    micros_endpoint_t proc_endpoint,
    const struct micros_vfs_io *io,
    char *buf,
    size_t cap
);
enum micros_vfs_core_error vfs_proc_sys_handle_perf_samples_read(
    const struct micros_vfs_state *state,
    size_t process_slot,
    struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_proc_sys_handle_perf_ctl_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_proc_sys_handle_aslr_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_proc_sys_handle_vm_reclaim_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_proc_sys_handle_rng_driver_read(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_proc_sys_handle_rng_driver_write(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error vfs_proc_sys_handle_service_ctl_write(
    const struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

/* /dev/{null,zero,full,urandom,random} CSPRNG and chardev I/O owned by vfs_dev_csprng.c. */
enum micros_vfs_core_error vfs_dev_handle_chardev_write(
    struct micros_vfs_state *state,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
enum micros_vfs_core_error vfs_dev_handle_chardev_read(
    struct micros_vfs_state *state,
    size_t process_slot,
    const struct micros_vfs_open_file *open_file,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

#endif
