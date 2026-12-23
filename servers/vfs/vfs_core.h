#ifndef MICROS_SERVERS_VFS_CORE_H
#define MICROS_SERVERS_VFS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fb.h"
#include "micros/input.h"
#include "micros/userfs.h"
#include "micros/vt.h"
#include "lib/tty/tty_ldisc.h"
#include "micros/blk.h"
#include "micros/blk_crypt.h"
#include "micros/blk_part.h"
#include "micros/container.h"
#include "micros/endpoint.h"
#include "micros/ext2.h"
#ifndef MICROS_VFS_BUILTIN_SECONDARY_FS
#ifdef MICROS_BUILD_FULL_OS
#define MICROS_VFS_BUILTIN_SECONDARY_FS 0
#else
#define MICROS_VFS_BUILTIN_SECONDARY_FS 1
#endif
#endif
#if MICROS_VFS_BUILTIN_SECONDARY_FS
#include "micros/fat32.h"
#endif
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/lockstat.h"
#include "micros/net.h"
#include "micros/perf.h"
#include "micros/platform_control.h"
#include "micros/kernel_objects.h"
#include "micros/pm.h"
#include "micros/ramfs.h"
#include "micros/rs.h"
#include "micros/sandbox.h"
#include "micros/spawn.h"
#include "micros/termios.h"
#include "micros/tty.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"

enum {
    VFS_PROCESS_CAPACITY = PROCESS_CAPACITY,
    VFS_DESCRIPTOR_CAPACITY = 32,
    VFS_OPEN_FILE_CAPACITY =
        VFS_PROCESS_CAPACITY * VFS_DESCRIPTOR_CAPACITY,
    VFS_VNODE_CAPACITY = 512,
    VFS_VNODE_HASH_BUCKETS = 1024,
    VFS_BACKEND_REFERENCE_THRESHOLD = 256,
    VFS_PENDING_OPERATION_CAPACITY = 32,
    VFS_ASYNC_MFS_SLOTS = 8,
    VFS_PIPE_CAPACITY = 16,
    VFS_LOCK_CAPACITY = 128,
    VFS_PTY_OUTPUT_CAPACITY = 512,
    VFS_SOCKET_CAPACITY = 32,
    VFS_SOCKET_BUF_SIZE = 2048,
    VFS_SOCKET_DGRAM_MAX = 8,
    VFS_SOCKET_RIGHTS_MAX = 8,
    VFS_SOCKET_BACKLOG_MAX = 8,
    VFS_MOUNT_CAPACITY = 16,
    VFS_TMPFS_CAPACITY = 4,
    VFS_TMPFS_INODE_CAPACITY = 128,
    VFS_TMPFS_DIRENT_CAPACITY = 128,
    VFS_TMPFS_BLOCK_CAPACITY = 32,
    VFS_TMPFS_DIRECT_BLOCKS = 32,
    VFS_TMPFS_DEFAULT_BYTES = 65536,
    VFS_UNVEIL_ENTRY_CAPACITY = 128,
    VFS_UNVEIL_PER_PROC_MAX = 16,
    VFS_UNVEIL_NAME_CAP = 48,
    VFS_9P_CAPACITY = 2,
    VFS_9P_NODE_CAPACITY = 64,
    VFS_VDISK_CAPACITY = PLATFORM_MAX_BLK_DEVICES,
    VFS_PART_CAPACITY = 16,
    VFS_VFAT_CAPACITY = 2,
    VFS_VFAT_NODE_CAPACITY = 64,
    VFS_EXT2_CAPACITY = 2,
};
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
#define VFS_TEST_MESSAGE_DRAIN UINT32_C(0x0004ff01)
#endif

enum vfs_core_error {
    VFS_CORE_OK = 0,
    VFS_CORE_ERROR_ARGUMENT,
    VFS_CORE_ERROR_INVARIANT,
};

enum vfs_phase {
    VFS_PHASE_UNINITIALIZED = 0,
    VFS_PHASE_READY_UNMOUNTED,
    VFS_PHASE_MOUNTED,
};

enum vfs_process_state {
    VFS_PROCESS_FREE = 0,
    VFS_PROCESS_ACTIVE,
};

enum vfs_open_file_state {
    VFS_OPEN_FILE_FREE = 0,
    VFS_OPEN_FILE_ACTIVE,
};

enum vfs_vnode_state {
    VFS_VNODE_FREE = 0,
    VFS_VNODE_ACTIVE,
};

enum vfs_object_kind {
    VFS_OBJECT_NONE = 0,
    VFS_OBJECT_RAMFS,
    VFS_OBJECT_CONSOLE,
    VFS_OBJECT_PIPE,
    VFS_OBJECT_PTY_MASTER,
    VFS_OBJECT_PTY_SLAVE,
    VFS_OBJECT_SOCKET,
    VFS_OBJECT_CHARDEV,
    VFS_OBJECT_VIRTUAL,
};

enum vfs_virtual_id {
    VFS_DEV_NULL = 1,
    VFS_DEV_ZERO = 2,
    VFS_DEV_FULL = 3,
    VFS_DEV_URANDOM = 4,
    VFS_DEV_RANDOM = 5,
    VFS_DEV_STDIN = 6,
    VFS_DEV_STDOUT = 7,
    VFS_DEV_STDERR = 8,

    VFS_VIRT_DEV_DIR = 0x0001,
    VFS_VIRT_DEV_PTS_DIR = 0x0002,
    VFS_VIRT_DEV_MAPPER_DIR = 0x0003,
    VFS_VIRT_PROC_DIR = 0x0010,
    VFS_VIRT_PROC_VERSION = 0x0011,
    VFS_VIRT_PROC_MOUNTS = 0x0012,
    VFS_VIRT_PROC_UPTIME = 0x0013,
    VFS_VIRT_PROC_CPUINFO = 0x0014,
    VFS_VIRT_PROC_MEMINFO = 0x0015,
    VFS_VIRT_PROC_SELF = 0x0016,
    VFS_VIRT_PROC_SERVICES = 0x0017,
    VFS_VIRT_PROC_NET_DIR = 0x0018,
    VFS_VIRT_PROC_NET_DEV = 0x0019,
    VFS_VIRT_PROC_NET_TCP = 0x001a,
    VFS_VIRT_PROC_NET_UDP = 0x001b,
    VFS_VIRT_PROC_NET_ARP = 0x001c,
    VFS_VIRT_PROC_NET_ROUTE = 0x001d,
    VFS_VIRT_PROC_NET_FW = 0x001e,
    VFS_VIRT_PROC_NET_CONNTRACK = 0x001f,
    VFS_VIRT_PROC_NET_CTL = 0x0020,
    VFS_VIRT_PROC_STAT = 0x0021,
    VFS_VIRT_PROC_VMSTAT = 0x0022,
    VFS_VIRT_PROC_PERF_DIR = 0x0023,
    VFS_VIRT_PROC_PERF_STAT = 0x0024,
    VFS_VIRT_PROC_PERF_SAMPLES = 0x0025,
    VFS_VIRT_PROC_PERF_CTL = 0x0026,
    VFS_VIRT_PROC_SYS_DIR = 0x0027,
    VFS_VIRT_PROC_SYS_KERNEL_DIR = 0x0028,
    VFS_VIRT_PROC_SYS_ASLR = 0x0029,
    VFS_VIRT_PROC_NET_WG = 0x002a,
    VFS_VIRT_PROC_SWAPS = 0x002b,
    VFS_VIRT_PROC_SYS_VM_DIR = 0x002c,
    VFS_VIRT_PROC_SYS_VM_RECLAIM = 0x002d,
    VFS_VIRT_PROC_SYS_HOSTNAME = 0x002e,
    VFS_VIRT_PROC_CGROUPS = 0x002f,
    VFS_VIRT_PROC_LOCKSTAT = 0x0030,
    VFS_VIRT_PROC_BLK = 0x0031,
    VFS_VIRT_PROC_NET_NETNS = 0x0032,
    VFS_VIRT_PROC_NET_NAT = 0x0033,
    VFS_VIRT_PROC_NET_BRIDGE = 0x0034,
    VFS_VIRT_PROC_NET_ROUTE6 = 0x0035,
    VFS_VIRT_PROC_PLATFORM = 0x0036,
    VFS_VIRT_PROC_RNG_DRIVER = 0x0037,
    VFS_VIRT_PROC_SERVICE_CTL = 0x0038,
    VFS_VIRT_DEV_INPUT_DIR = 0x0039,
    VFS_VIRT_DEV_FB0 = 0x003a,
    VFS_VIRT_DEV_INPUT0 = 0x003b,
    VFS_VIRT_DEV_TTY0 = 0x003c,
    VFS_VIRT_DEV_TTY1 = 0x003d,
    VFS_VIRT_DEV_TTY2 = 0x003e,
    VFS_VIRT_DEV_TTY3 = 0x003f,
    VFS_VIRT_DEV_TTY4 = 0x0040,
    VFS_VIRT_DEV_VTM0 = 0x0041,
    VFS_VIRT_DEV_VTM1 = 0x0042,
    VFS_VIRT_DEV_VTM2 = 0x0043,
    VFS_VIRT_DEV_VTM3 = 0x0044,
    VFS_VIRT_DEV_VTM4 = 0x0045,
    VFS_VIRT_PROC_VT = 0x0046,
    VFS_VIRT_PROC_FB_DRIVER = 0x0047,
    VFS_VIRT_PROC_INPUT_DRIVER = 0x0048,
    VFS_VIRT_PROC_FS_DRIVER = 0x0049,
    VFS_VIRT_PROC_SYS_VM_DROP_CACHES = 0x004a,
};

enum vfs_service_ctl_target {
    VFS_SVC_CTL_CRASH_BLK = 1,
    VFS_SVC_CTL_CRASH_TTY = 2,
    VFS_SVC_CTL_CRASH_MFS = 3,
    VFS_SVC_CTL_CRASH_NET = 4,
    VFS_SVC_CTL_CRASH_SCHED = 5,
};

enum vfs_rng_driver_op {
    VFS_RNG_DRV_AUTH = 1,
    VFS_RNG_DRV_FEED = 2,
    VFS_RNG_DRV_NEED = 3,
    VFS_RNG_DRV_DETACH = 4,
};

enum vfs_virt_subkind {
    VFS_VIRT_SUB_NONE = 0,
    VFS_VIRT_SUB_PID_DIR = 1,
    VFS_VIRT_SUB_PID_STATUS = 2,
    VFS_VIRT_SUB_PID_LIMITS = 3,
    VFS_VIRT_SUB_PID_MAPS = 4,
    VFS_VIRT_SUB_PID_NS = 5,
    VFS_VIRT_SUB_PID_CGROUP = 6,
    VFS_VIRT_SUB_LOOP = 7,
    VFS_VIRT_SUB_CRYPT = 8,
    VFS_VIRT_SUB_VDISK = 9,
    VFS_VIRT_SUB_PART = 10,
    VFS_VIRT_SUB_USERFS = 11,
};

enum vfs_pending_state {
    VFS_PENDING_NONE = 0,
    VFS_PENDING_TTY_READ_WAIT_COMPLETION,
    VFS_PENDING_TTY_WRITE_WAIT_COMPLETION = 3,
    VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT,
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE = 6,
#endif
    VFS_PENDING_TTY_READ_QUEUED = 7,
    VFS_PENDING_TTY_WRITE_QUEUED = 8,
    VFS_PENDING_MFS_READ_ASYNC = 9,
    VFS_PENDING_MFS_WRITE_ASYNC = 10,
    VFS_PENDING_MFS_READ_QUEUED = 11,
    VFS_PENDING_MFS_WRITE_QUEUED = 12,
    VFS_PENDING_MFS_CANCELLED = 13,
};

enum vfs_page_owner {
    VFS_PAGE_FREE = 0,
    VFS_PAGE_SYNCHRONOUS,
    VFS_PAGE_TTY_READ,
    VFS_PAGE_TTY_WRITE,
};

enum vfs_spawn_phase {
    VFS_SPAWN_IDLE = 0,
    VFS_SPAWN_IMAGE_PREPARED,
    VFS_SPAWN_DESCRIPTORS_PREPARED,
    VFS_SPAWN_HIDDEN_COMMITTED,
};

enum vfs_client_direction {
    VFS_CLIENT_FROM_APPLICATION = 0,
    VFS_CLIENT_TO_APPLICATION,
};

enum vfs_client_result {
    VFS_CLIENT_OK = 0,
    VFS_CLIENT_REJECTED,
    VFS_CLIENT_INVARIANT,
};

enum vfs_backend_grant_result {
    VFS_BACKEND_GRANT_OK = 0,
    VFS_BACKEND_GRANT_CAPACITY,
    VFS_BACKEND_GRANT_DEAD_ENDPOINT,
    VFS_BACKEND_GRANT_INVARIANT,
};

enum vfs_backend_status {
    VFS_BACKEND_OK = 0,
    VFS_BACKEND_INVARIANT,
};

enum vfs_ramfs_operation {
    VFS_RAMFS_MOUNT = 1,
    VFS_RAMFS_LOOKUP,
    VFS_RAMFS_CREATE,
    VFS_RAMFS_MKDIR,
    VFS_RAMFS_READ,
    VFS_RAMFS_WRITE,
    VFS_RAMFS_GETDENTS,
    VFS_RAMFS_PUTNODE,
    VFS_RAMFS_UNLINK,
    VFS_RAMFS_RMDIR,
    VFS_RAMFS_RENAME,
    VFS_RAMFS_LINK,
    VFS_RAMFS_TRUNCATE,
    VFS_RAMFS_MKFIFO,
    VFS_RAMFS_FSYNC,
    VFS_RAMFS_SETATTR,
    VFS_RAMFS_SYMLINK,
    VFS_RAMFS_READLINK,
    VFS_RAMFS_MKSOCK,
    VFS_RAMFS_UNMOUNT,
    VFS_RAMFS_STATVFS,
    VFS_RAMFS_STAT_META,
    VFS_RAMFS_SWAP_MAP,
    VFS_RAMFS_SWAP_UNPIN,
};

enum vfs_tty_operation {
    VFS_TTY_SUBMIT_READ = 1,
    VFS_TTY_SUBMIT_WRITE,
    VFS_TTY_CANCEL,
    VFS_TTY_COLLECT,
    VFS_TTY_GET_TERMIOS,
    VFS_TTY_SET_TERMIOS,
    VFS_TTY_FLUSH,
    VFS_TTY_GET_WINSIZE,
    VFS_TTY_SET_WINSIZE,
    VFS_TTY_DRAIN,
    VFS_TTY_FLOW,
    VFS_TTY_CLOCK,
    VFS_TTY_POLL,
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    VFS_TTY_TEST_DRAIN,
#endif
};

enum vfs_trusted_result {
    VFS_TRUSTED_OK = 0,
    VFS_TRUSTED_NO_SPACE,
    VFS_TRUSTED_EXISTS,
    VFS_TRUSTED_NOT_FOUND,
    VFS_TRUSTED_BUSY,
    VFS_TRUSTED_PENDING,
};

enum vfs_waiter_kind {
    VFS_WAITER_NONE = 0,
    VFS_WAITER_PIPE = 1,
    VFS_WAITER_PTY = 2,
    VFS_WAITER_BG_JOB = 3,
    VFS_WAITER_FLOCK = 4,
    VFS_WAITER_POLL = 5,
    VFS_WAITER_SOCKET = 6,
    VFS_WAITER_DEV = 7,
    VFS_WAITER_USERFS = 8,
};

#define VFS_TMPFS_NODE_TAG UINT64_C(0x8000000000000000)

#define VFS_MAP_PIN_WRITABLE UINT16_C(0x8000)
#define VFS_MAP_PIN_MOUNT_SHIFT 11U
#define VFS_MAP_PIN_MOUNT_MASK UINT16_C(0x7800)
#define VFS_MAP_PIN_VNODE_MASK UINT16_C(0x07ff)

_Static_assert(
    VFS_VNODE_CAPACITY <= VFS_MAP_PIN_VNODE_MASK,
    "vnode refs must fit in map_pin vnode bits"
);
_Static_assert(
    VFS_MOUNT_CAPACITY <= 16,
    "mount ids must fit in 4 map_pin bits"
);

enum vfs_mount_kind {
    VFS_MOUNT_KIND_FREE = 0,
    VFS_MOUNT_KIND_ROOT = 1,
    VFS_MOUNT_KIND_TMPFS = 2,
    VFS_MOUNT_KIND_BIND = 3,
    VFS_MOUNT_KIND_MFS_BLK = 4,
    VFS_MOUNT_KIND_9P = 5,
    VFS_MOUNT_KIND_VFAT = 6,
    VFS_MOUNT_KIND_EXT2 = 7,
    VFS_MOUNT_KIND_USERFS = 8,
};

enum vfs_blk_dev_kind {
    VFS_BLK_DEV_NONE = 0,
    VFS_BLK_DEV_LOOP = 1,
    VFS_BLK_DEV_CRYPT = 2,
    VFS_BLK_DEV_VDISK = 3,
    VFS_BLK_DEV_PART = 4,
};

struct vfs_mount {
    uint8_t kind;
    uint8_t parent_mount_id;
    uint8_t tmpfs_slot;
    uint8_t source_mount_id;
    uint32_t flags;
    uint64_t mountpoint_node;
    uint64_t root_node;
    uint16_t mountpoint_vnode;
    uint16_t root_vnode;
    uint32_t max_bytes;
    char source[31];
    uint8_t ns_mask;
    char target[64];
};

_Static_assert(sizeof(struct vfs_mount) == 128, "mount entry stays bounded");

struct vfs_container_proc {
    uint64_t ns_pid;
    uint8_t mnt_ns;
    uint8_t pid_ns;
    uint8_t uts_ns;
    uint8_t cgroup_id;
    uint8_t net_ns;
    uint8_t reserved[3];
};

struct vfs_cgroup_view {
    uint8_t in_use;
    uint8_t pids_current;
    uint16_t pids_max;
    uint16_t cpu_weight;
    uint16_t reserved;
    uint32_t memory_max_pages;
    char name[24];
};

_Static_assert(sizeof(struct vfs_container_proc) == 16, "container_proc stays compact");
_Static_assert(sizeof(struct vfs_cgroup_view) == 36, "cgroup_view stays compact");

struct vfs_tmpfs_instance {
    uint8_t in_use;
    uint8_t mount_id;
    uint16_t root_ino;
    uint16_t used_blocks;
    uint16_t max_blocks;
    uint16_t used_inodes;
    uint16_t reserved;
    uint32_t generation_counter;
};

struct vfs_tmpfs_inode {
    uint64_t size;
    uint64_t atime_ns;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t generation;
    uint16_t nlink;
    uint16_t open_refs;
    uint16_t parent_ino;
    uint8_t in_use;
    uint8_t fs_slot;
    uint8_t blocks[VFS_TMPFS_DIRECT_BLOCKS];
};

_Static_assert(
    VFS_SYMLINK_MAX >= VFS_NAME_MAX + 1,
    "path_walk_comp_buf must fit a NUL-terminated VFS_NAME_MAX component"
);

struct vfs_tmpfs_dirent {
    uint16_t parent_ino;
    uint16_t child_ino;
    uint8_t in_use;
    uint8_t fs_slot;
    uint8_t name_len;
    uint8_t reserved;
    uint8_t name[VFS_NAME_MAX];
    uint8_t name_pad;
};

struct vfs_tmpfs_state {
    struct vfs_tmpfs_instance instances[VFS_TMPFS_CAPACITY];
    struct vfs_tmpfs_inode inodes[VFS_TMPFS_INODE_CAPACITY];
    struct vfs_tmpfs_dirent dirents[VFS_TMPFS_DIRENT_CAPACITY];
    uint8_t block_used[VFS_TMPFS_BLOCK_CAPACITY];
    _Alignas(4096) uint8_t data_blocks[VFS_TMPFS_BLOCK_CAPACITY][VFS_TRANSFER_MAX];
};

struct vfs_process_record {
    enum vfs_process_state state;
    endpoint_t endpoint;
    uint16_t root_vnode;
    uint16_t working_directory_vnode;
    uint16_t descriptors[VFS_DESCRIPTOR_CAPACITY];
    uint16_t map_pins[VFS_MAP_PIN_CAPACITY];
    uint8_t descriptor_flags[VFS_DESCRIPTOR_CAPACITY];
    bool has_ctty;
    bool bg_ttin_pending;
    uint8_t ngroups;
    uint8_t waiter_kind;
    uint64_t semantic_pid;
    uint64_t pgid;
    uint64_t sid;
    uint64_t bg_ttin_reply_token;
    uint32_t ruid;
    uint32_t euid;
    uint32_t rgid;
    uint32_t egid;
    uint32_t umask;
    uint8_t root_mount_id;
    uint8_t cwd_mount_id;
    uint16_t cred_reserved;
    uint32_t groups[PM_CRED_GROUPS_MAX];
};

struct vfs_rlimit_pair {
    uint64_t cur;
    uint64_t max;
};

enum vfs_unveil_kind {
    VFS_UNVEIL_KIND_FREE = 0,
    VFS_UNVEIL_KIND_DIR_NODE = 1,
    VFS_UNVEIL_KIND_PARENT_NAME = 2,
    VFS_UNVEIL_KIND_VIRTUAL_PREFIX = 3,
};

struct vfs_sandbox_state {
    uint32_t flags;
    uint32_t promises;
    uint32_t exec_promises;
    uint8_t kill_pending;
    uint8_t killed;
    uint16_t unveil_count;
};

struct vfs_unveil_entry {
    uint64_t node;
    uint8_t in_use;
    uint8_t kind;
    uint8_t mount_id;
    uint8_t perms;
    uint16_t owner_slot;
    uint16_t name_len;
    char name[VFS_UNVEIL_NAME_CAP];
};

_Static_assert(
    sizeof(struct vfs_sandbox_state) == 16,
    "micros_vfs_sandbox_state must stay compact"
);
_Static_assert(
    sizeof(struct vfs_unveil_entry) == 64,
    "micros_vfs_unveil_entry must stay compact"
);

_Static_assert(
    sizeof(struct vfs_process_record) == 216,
    "micros_vfs_process_record must remain tightly packed without unnamed padding"
);

struct vfs_open_file {
    uint64_t position;
    uint32_t reference_count;
    union {
        struct {
            uint16_t vnode;
            union {
                uint16_t pipe;
                uint16_t pty;
                uint16_t socket;
                uint16_t special;
                uint16_t mount_id;
            };
        };
        endpoint_t proc_endpoint;
    };
    uint16_t open_flags;
    uint16_t access;
    uint8_t state;
    uint8_t kind;
    union {
        uint8_t virt_subkind;
        uint8_t pipe_mount_id;
    };
    uint8_t virt_flags;
};

#define VFS_VIRT_FLAG_EOF         UINT8_C(0x01)
#define VFS_OPEN_FLAG_UNVEIL_EXEC UINT8_C(0x02)

_Static_assert(
    sizeof(struct vfs_open_file) == 24,
    "micros_vfs_open_file must remain tightly packed without unnamed padding"
);

struct vfs_vnode {
    uint64_t node;
    uint64_t size;
    uint32_t mode;
    uint32_t local_reference_count;
    uint32_t backend_reference_count;
    uint32_t uid;
    uint32_t gid;
    uint8_t state;
    bool mount_root;
    uint8_t lock_waiter_first; /* One-based process slot waiting in F_SETLKW. */
    uint8_t lock_waiter_last;
};

_Static_assert(
    sizeof(struct vfs_vnode) == 40,
    "micros_vfs_vnode must remain tightly packed without unnamed padding"
);

struct vfs_pending_operation {
    enum vfs_pending_state state;
    uint16_t process_slot;
    uint16_t descriptor;
    uint16_t open_file;
    uint16_t vnode;
    endpoint_t endpoint;
    uint32_t flags;
    grant_t application_grant;
    grant_t tty_grant;
    uint8_t read_interval;
    uint8_t async_buf_slot;
    uint16_t reserved;
    uint64_t reply_token;
    uint64_t application_offset;
    uint64_t count;
    uint64_t request_id;
    uint64_t enqueue_seq;
    uint64_t file_offset;
};

_Static_assert(
    sizeof(struct vfs_pending_operation) == 80,
    "vfs_pending_operation must remain tightly packed without unnamed padding"
);

struct vfs_spawn_transaction {
    enum vfs_spawn_phase phase;
    bool trusted_init;
    uint8_t descriptor_action_count;
    uint8_t child_root_mount_id;
    uint8_t child_cwd_mount_id;
    endpoint_t parent_endpoint;
    uint32_t request_size;
    uint32_t executable_size;
    uint16_t executable_vnode;
    uint8_t exec_mount_id;
    uint8_t reserved1;
    bool interp_rewritten;
    grant_t executable_grant;
    grant_t request_grant;
    uint64_t pm_spawn_token;
    uint64_t image_token;
    uint64_t semantic_pid;
    uint64_t descriptor_token;
    uint16_t child_root_vnode;
    uint16_t child_working_directory_vnode;
    uint16_t child_descriptors[VFS_DESCRIPTOR_CAPACITY];
    endpoint_t child_endpoint;
    struct spawn_descriptor_action
        descriptor_actions[SPAWN_DESCRIPTOR_ACTION_CAPACITY];
};

struct vfs_pipe {
    uint16_t vnode; /* 0 for anonymous pipe; one-based VFS vnode ref for named FIFO. */
    uint16_t reader_count; /* Count of active open_files with READ access on this pipe. */
    uint16_t writer_count; /* Count of active open_files with WRITE access on this pipe. */
    uint16_t head;
    uint16_t count;
    uint16_t first_waiter; /* One-based process slot (I/O read/write waiters). */
    uint16_t last_waiter;
    uint16_t open_waiter_first; /* One-based process slot (FIFO open rendezvous waiters). */
    uint16_t open_waiter_last;
    uint16_t reserved;
    uint8_t bytes[VFS_PIPE_BUF];
};

struct vfs_pipe_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    endpoint_t endpoint;
    grant_t grant;
    uint32_t count;
    uint32_t type;
    uint16_t pipe;
    uint16_t descriptor;
    uint16_t previous;
    uint16_t next;
};

enum vfs_pty_queue {
    VFS_PTY_MASTER_READ = 0,
    VFS_PTY_MASTER_WRITE,
    VFS_PTY_SLAVE_READ,
    VFS_PTY_SLAVE_WRITE,
    VFS_PTY_QUEUE_COUNT,
};

struct vfs_pty {
    uint64_t session;
    uint64_t foreground;
    uint64_t hangup_session;
    uint64_t hangup_group;
    uint64_t input_signal_group; /* Captured at detach; live signals use foreground. */
    uint8_t input_signals; /* TTY signal bits; survives close until PM consumes them. */
    bool master_open;
    uint16_t slave_refs;
    bool granted;
    bool unlocked;
    bool slave_closed;
    uint32_t uid;
    uint32_t gid;
    uint16_t first_waiter[VFS_PTY_QUEUE_COUNT];
    uint16_t last_waiter[VFS_PTY_QUEUE_COUNT];
    uint16_t output_head;
    uint16_t output_count;
    uint64_t tick_base;
    struct tty_ldisc line;
    uint32_t input_tick_delta[TTY_LDISC_INPUT_CAPACITY];
    uint8_t output[VFS_PTY_OUTPUT_CAPACITY];
};

struct vfs_pty_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    uint64_t admitted_at;
    endpoint_t endpoint;
    grant_t grant;
    uint16_t count;
    uint16_t committed;
    uint16_t descriptor;
    uint16_t pair;
    uint16_t previous;
    uint16_t next;
    uint8_t queue;
    bool waiting_for_input_space;
    uint8_t reserved[2];
};

struct vfs_bg_job {
    uint64_t grant_offset;
    grant_t grant;
    uint32_t count;
    uint32_t command;
    uint32_t type;
    uint16_t descriptor;
    uint16_t pty; /* 0 for console; 1..VFS_PTY_CAPACITY for PTY slave. */
    bool is_ttou;
    uint8_t reserved[3];
};

struct vfs_flock_entry {
    uint64_t start;
    uint64_t end; /* Inclusive end byte offset (INT64_MAX represents to-EOF). */
    uint16_t vnode; /* 0 = free; 1..VFS_VNODE_CAPACITY. */
    uint16_t owner_slot; /* 1..PROCESS_CAPACITY if !is_ofd; 1..OPEN_FILE_CAPACITY if is_ofd. */
    uint8_t lock_type; /* VFS_LOCK_RD or VFS_LOCK_WR. */
    uint8_t is_ofd; /* 0 = process-associated lock; 1 = open file description lock. */
    uint8_t reserved[2];
};

_Static_assert(sizeof(struct vfs_flock_entry) == 24, "flock entry stays bounded");

struct vfs_lock_waiter {
    uint64_t reply_token;
    uint64_t start;
    uint64_t end;
    endpoint_t endpoint;
    uint16_t vnode;
    uint16_t descriptor;
    uint16_t previous;
    uint16_t next;
    uint16_t open_file; /* One-based open_file slot when is_ofd != 0; 0 otherwise. */
    uint8_t lock_type;
    uint8_t is_ofd;
    uint8_t is_bsd;
    uint8_t reserved[7];
};

struct vfs_poll_waiter {
    uint64_t reply_token;
    endpoint_t endpoint;
    uint32_t want_in;
    uint32_t want_out;
    uint32_t check_valid;
    uint8_t reserved1[24];
};

enum vfs_socket_state {
    VFS_SOCK_FREE = 0,
    VFS_SOCK_UNBOUND,
    VFS_SOCK_BOUND,
    VFS_SOCK_LISTENING,
    VFS_SOCK_CONNECTING,
    VFS_SOCK_CONNECTED,
    VFS_SOCK_CLOSED_PEER,
};

enum vfs_socket_waiter_op {
    VFS_SOCK_WAIT_NONE = 0,
    VFS_SOCK_WAIT_ACCEPT = 1,
    VFS_SOCK_WAIT_RECV = 2,
    VFS_SOCK_WAIT_SEND = 3,
    VFS_SOCK_WAIT_CONNECT = 4,
};

struct vfs_socket_dgram {
    uint16_t length;
    uint8_t rights_count;
    uint8_t family;
    uint16_t port;
    uint16_t path_len;
    uint32_t ipv4;
    uint8_t path[VFS_SOCKET_UNIX_PATH_MAX];
};

struct vfs_socket {
    uint8_t state;
    uint8_t domain;
    uint8_t sock_type;
    uint8_t protocol;
    uint32_t net_handle;
    uint16_t net_poll_mask;
    uint16_t open_refs;
    uint16_t peer;
    uint16_t listener;
    uint16_t backlog_limit;
    uint16_t accept_head;
    uint16_t accept_count;
    uint16_t accept_queue[VFS_SOCKET_BACKLOG_MAX];
    uint64_t bound_node;
    uint32_t local_ipv4;
    uint16_t local_port;
    uint16_t peer_port;
    uint32_t peer_ipv4;
    uint16_t local_path_len;
    uint16_t peer_path_len;
    uint8_t local_path[VFS_SOCKET_UNIX_PATH_MAX];
    uint8_t peer_path[VFS_SOCKET_UNIX_PATH_MAX];
    uint8_t shut_rd;
    uint8_t shut_wr;
    uint8_t peer_shut_wr;
    uint8_t peer_reset;
    uint8_t reuseaddr;
    uint8_t tcp_nodelay;
    uint8_t keepalive;
    uint8_t broadcast;
    uint8_t linger_onoff;
    uint8_t net_ns;
    uint8_t net_reset;
    uint8_t reserved_flags[2];
    uint32_t linger_sec;
    int32_t so_error;
    uint32_t sndbuf;
    uint32_t rcvbuf;
    uint64_t rcvtimeo_sec;
    uint64_t rcvtimeo_usec;
    uint64_t sndtimeo_sec;
    uint64_t sndtimeo_usec;
    uint64_t peer_pid;
    uint32_t peer_uid;
    uint32_t peer_gid;
    uint16_t rx_head;
    uint16_t rx_count;
    uint16_t dgram_head;
    uint16_t dgram_count;
    uint16_t rights_head;
    uint16_t rights_count;
    uint16_t rights_files[VFS_SOCKET_RIGHTS_MAX];
    uint16_t rx_waiter_first;
    uint16_t rx_waiter_last;
    uint16_t tx_waiter_first;
    uint16_t tx_waiter_last;
    struct vfs_socket_dgram dgrams[VFS_SOCKET_DGRAM_MAX];
    uint8_t rx_buf[VFS_SOCKET_BUF_SIZE];
};

struct vfs_socket_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    endpoint_t endpoint;
    grant_t grant;
    uint32_t count;
    uint32_t msg_flags;
    uint32_t req_type;
    uint16_t socket;
    uint16_t descriptor;
    uint16_t previous;
    uint16_t next;
    uint8_t op;
    uint8_t max_fds;
    uint8_t fd_flags;
    uint8_t reserved;
};

struct vfs_dev_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    endpoint_t endpoint;
    grant_t grant;
    uint32_t count;
    uint32_t req_type;
    uint32_t fb_req_id;
    uint16_t special;
    uint16_t open_file_ref;
    uint8_t is_write;
    uint8_t is_positional;
    uint8_t fb_op;
    uint8_t reserved[5];
};

struct vfs_userfs_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    endpoint_t endpoint;
    grant_t grant;
    uint32_t count;
    uint32_t req_id;
    uint16_t open_file_ref;
    uint16_t descriptor;
    uint8_t userfs_slot;
    uint8_t mount_id;
    uint8_t op;
    uint8_t sub_flags;
    uint32_t extra_arg;
    uint32_t orig_msg_type;
};

union vfs_waiter {
    struct vfs_pipe_waiter pipe;
    struct vfs_pty_waiter pty;
    struct vfs_bg_job bg_job;
    struct vfs_lock_waiter flock;
    struct vfs_poll_waiter poll;
    struct vfs_socket_waiter socket;
    struct vfs_dev_waiter dev;
    struct vfs_userfs_waiter userfs;
};

_Static_assert(sizeof(struct vfs_dev_waiter) == 48, "dev_waiter stays bounded");
_Static_assert(sizeof(struct vfs_userfs_waiter) == 48, "userfs_waiter stays bounded");

_Static_assert(sizeof(struct vfs_bg_job) == 32, "bg_job stays bounded");
_Static_assert(sizeof(struct vfs_lock_waiter) == 48, "lock_waiter stays bounded");
_Static_assert(sizeof(struct vfs_poll_waiter) == 48, "poll_waiter stays bounded");
_Static_assert(sizeof(struct vfs_socket_waiter) == 48, "socket_waiter stays bounded");
_Static_assert(sizeof(union vfs_waiter) == 48, "unified waiter stays bounded");

#define VFS_SHUTDOWN_QUIESCING UINT8_C(0x01)
#define VFS_SHUTDOWN_UNMOUNTED UINT8_C(0x02)
#define VFS_SHUTDOWN_DEFINED_MASK \
    (VFS_SHUTDOWN_QUIESCING | VFS_SHUTDOWN_UNMOUNTED)

struct vfs_loop_dev {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mounted;
    uint8_t backing_mount_id;
    uint16_t backing_vnode;
    uint16_t open_refs;
    uint16_t crypt_refs;
    uint16_t reserved;
    uint64_t backing_node;
    uint64_t size_bytes;
    uint64_t reads;
    uint64_t writes;
    char backing_path[VFS_BLK_PATH_MAX];
};

struct vfs_crypt_dev {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mounted;
    uint8_t backing_is_loop;
    uint8_t backing_loop_slot;
    uint8_t backing_mount_id;
    uint16_t backing_vnode;
    uint16_t open_refs;
    uint16_t reserved;
    uint64_t backing_node;
    uint64_t backing_blocks;
    uint64_t tag_blocks;
    uint64_t data_blocks;
    uint64_t reads;
    uint64_t writes;
    uint64_t auth_failures;
    uint8_t uuid[BLK_CRYPT_UUID_BYTES];
    uint8_t master_key[BLK_CRYPT_KEY_BYTES];
    char name[VFS_BLK_NAME_MAX];
    char backing_path[VFS_BLK_PATH_MAX];
};

struct vfs_mfs_blk_vol {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t dev_kind;
    uint8_t dev_slot;
    uint8_t reserved[3];
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t imap_block;
    uint32_t zmap_block;
    uint32_t inode_table_block;
    uint32_t first_data_block;
    uint32_t data_end;
    uint32_t reserved2;
    uint64_t mount_generation;
    uint64_t commit_seq;
};

struct vfs_vdisk_dev {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mounted;
    uint8_t name_letter; /* 'a'..'e' */
    uint32_t device_index;
    uint32_t slot_index;
    uint16_t open_refs;
    uint16_t reserved;
    uint64_t capacity_sectors;
};

struct vfs_part_dev {
    uint8_t in_use;
    uint8_t parent_kind; /* VFS_BLK_DEV_VDISK or VFS_BLK_DEV_LOOP */
    uint8_t parent_slot;
    uint8_t part_number; /* 1..BLK_PART_MAX */
    uint8_t mbr_type;
    uint8_t scheme;      /* BLK_PART_MBR or BLK_PART_GPT */
    uint8_t mounted;
    uint8_t reserved0;
    uint16_t open_refs;
    uint16_t reserved1;
    uint64_t start_lba;
    uint64_t sector_count;
};

#if MICROS_VFS_BUILTIN_SECONDARY_FS
struct vfs_vfat_node {
    uint8_t in_use;
    uint8_t is_dir;
    uint8_t is_root;
    uint8_t unlinked;
    uint8_t attr;
    uint8_t reserved[3];
    uint64_t node_handle;
    uint32_t refcount;
    uint32_t first_cluster;
    uint32_t dir_cluster;
    uint32_t dir_entry_index;
    uint32_t lfn_start_index;
    uint32_t size;
    uint32_t mode;
    uint16_t mtime_date;
    uint16_t mtime_time;
};

struct vfs_vfat_vol {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t dev_kind;
    uint8_t dev_slot;
    uint8_t reserved[3];
    uint32_t generation_counter;
    uint32_t free_clusters;
    uint32_t next_free_cluster;
    uint32_t reserved2;
    struct fat32_bpb bpb;
    struct vfs_vfat_node nodes[VFS_VFAT_NODE_CAPACITY];
};

struct vfs_ext2_vol {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t dev_kind;
    uint8_t dev_slot;
    uint8_t reserved[3];
    uint32_t generation_counter;
    uint32_t reserved2;
    struct ext2_super sb;
};

struct vfs_9p_node {
    uint8_t in_use;
    uint8_t qid_type;
    uint8_t io_mode;
    uint8_t is_root;
    uint32_t walk_fid;
    uint32_t io_fid;
    uint32_t iounit;
    uint32_t generation;
    uint32_t refcount;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t qid_path;
    uint64_t size;
    uint64_t readdir_idx;
    uint64_t readdir_p9_off;
};

struct vfs_9p_vol {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t reserved0;
    uint32_t device_index;
    uint32_t msize;
    uint32_t next_fid;
    uint32_t generation_counter;
    uint16_t next_tag;
    uint16_t reserved1;
    char tag[P9_MOUNT_TAG_BUF];
    struct vfs_9p_node nodes[VFS_9P_NODE_CAPACITY];
};
#endif

enum {
    VFS_VT_OUTPUT_CAPACITY = 1024,
    VFS_INPUT_RING_CAP = 32,
};

struct vfs_vt {
    bool initialized;
    uint16_t out_head;
    uint16_t out_count;
    struct tty_ldisc line;
    uint8_t out_buf[VFS_VT_OUTPUT_CAPACITY];
};

struct vfs_input_dev {
    endpoint_t driver_ep;
    uint16_t head;
    uint16_t count;
    char dev_name[INPUT_DEV_NAME_MAX];
    struct input_event ring[VFS_INPUT_RING_CAP];
};

struct vfs_fb_dev {
    endpoint_t driver_ep;
    bool registered;
    bool req_active;
    bool req_dispatched;
    uint16_t driver_open_file_ref;
    uint16_t req_waiter_slot;
    uint32_t next_req_id;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    struct fb_driver_req req;
};

enum {
    VFS_USERFS_HANDLE_CAP = 32,
    VFS_USERFS_CWD_CAP = 12,
};

enum vfs_userfs_txn_state {
    VFS_UFS_TXN_FREE = 0U,
    VFS_UFS_TXN_QUEUED = 1U,
    VFS_UFS_TXN_DISPATCHED = 2U,
};

enum vfs_userfs_barrier {
    UFS_BARRIER_SHARED_PATH = 0U,
    UFS_BARRIER_SHARED_NODE = 1U,
    UFS_BARRIER_OPEN_FILE = 2U,
    UFS_BARRIER_NODE = 3U,
    UFS_BARRIER_MOUNT = 4U,
};

struct vfs_userfs_txn_meta {
    uint8_t state;
    uint8_t slot_id;
    uint8_t barrier_kind;
    uint8_t canceled;
    uint16_t waiter_slot;
    uint16_t open_file_ref;
    uint16_t next_idx;
    uint16_t reserved;
    uint32_t req_id;
    uint64_t node_id;
};

struct vfs_userfs_slot {
    uint8_t in_use;
    uint8_t connected;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t max_inflight;
    uint8_t queued_count;
    uint8_t dispatched_count;
    uint8_t reserved0;
    uint16_t driver_open_file_ref;
    uint16_t queue_head;
    uint16_t queue_tail;
    uint16_t reserved1;
    endpoint_t driver_ep;
    uint32_t total_dispatched;
    uint64_t root_node_id;
    uint32_t max_observed_inflight;
    uint32_t reserved2;
    char fs_type[USERFS_TYPE_MAX];
    char tag[USERFS_TAG_MAX];
};

struct vfs_userfs_handle {
    uint8_t in_use;
    uint8_t mount_id;
    uint8_t slot_id;
    uint8_t is_dir;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t node_id;
    uint64_t size;
    uint64_t dir_cursor;
    char rel_path[96];
};

struct vfs_userfs_cwd {
    uint8_t in_use;
    uint8_t mount_id;
    uint16_t proc_slot;
    char rel_path[96];
};

struct vfs_state {
    uint64_t initialization_magic;
    enum vfs_phase phase;
    endpoint_t self_endpoint;
    endpoint_t vm_endpoint;
    endpoint_t pm_endpoint;
    endpoint_t ramfs_endpoint; /* Selected root filesystem endpoint. */
    endpoint_t tty_endpoint;
    endpoint_t net_endpoint; /* Optional isolated NET server endpoint (0 if absent). */
    endpoint_t rs_endpoint; /* Optional RS endpoint for supervision notifications (0 if absent). */
    bool mfs_root;
    bool ext2_root;
    bool console_tostop;
    uint8_t poll_waiter_count;
    uint8_t dynamic_mount_count;
    uint8_t reserved;
    uint64_t next_tty_request_id;
    uint64_t next_pending_seq;
    uint64_t last_image_token;
    uint64_t last_descriptor_token;
    uint32_t next_mfs_async_id;
    uint32_t ext2_inode_count;
    uint64_t ctty_sid;
    uint64_t ctty_fg_pgid;
    int64_t realtime_offset_ns;
    uint32_t csprng_key[8];
    uint64_t csprng_counter;
    bool csprng_seeded;
    bool csprng_hw_seeded;
    bool csprng_hw_unavailable;
    bool console_termios_cached;
    bool console_winsize_cached;
    uint32_t csprng_hw_reseed_ctr;
    struct termios_wire console_termios;
    struct tty_winsize_wire console_winsize;
    uint16_t next_ephemeral_port;
    uint8_t shutdown_flags;
    uint8_t mnt_ns_used_mask;
    uint8_t net_ns_used_mask;
    uint16_t indirect_mount_mask;
    uint8_t active_unveil_req;
    uint8_t active_sandbox_flags;
    uint16_t unveil_used_count;
    uint64_t tmp_dir_node_cached;
    bool swap_active;
    int32_t swap_priority;
    uint32_t swap_pages;
    uint64_t swap_node;
    char swap_path[64];
    uint8_t active_vt;
    uint32_t vt_generation;
    struct vfs_vt vts[VT_COUNT];
    struct vfs_input_dev input_dev;
    struct vfs_fb_dev fb_dev;
    uint32_t userfs_next_req_id;
    enum vfs_page_owner client_page_owner;
    enum vfs_page_owner backend_page_owner;
    enum vfs_page_owner tty_page_owner;
    uint8_t async_buf_in_use_mask;
    uint8_t async_mfs_inflight;
    uint16_t async_reserved;
    struct vfs_pending_operation pending_ops[VFS_PENDING_OPERATION_CAPACITY];
    struct vfs_spawn_transaction spawn;
    struct vfs_process_record
        processes[VFS_PROCESS_CAPACITY];
    struct vfs_rlimit_pair
        process_rlimits[VFS_PROCESS_CAPACITY][PM_RLIMIT_COUNT];
    struct vfs_sandbox_state
        sandbox[VFS_PROCESS_CAPACITY];
    struct vfs_container_proc
        container[VFS_PROCESS_CAPACITY];
    char uts_hostnames[UTS_NS_CAPACITY][UTS_HOSTNAME_MAX];
    struct vfs_cgroup_view
        cgroups[CGROUP_CAPACITY];
    struct vfs_unveil_entry
        unveil_pool[VFS_UNVEIL_ENTRY_CAPACITY];
    uint8_t path_walk_comp_buf[VFS_SYMLINK_MAX];
    struct vfs_open_file
        open_files[VFS_OPEN_FILE_CAPACITY];
    struct vfs_vnode vnodes[VFS_VNODE_CAPACITY];
    uint16_t vnode_hash_head[VFS_VNODE_HASH_BUCKETS]; /* 0 = empty; 1..VNODE_CAPACITY = slot+1 */
    uint16_t vnode_hash_next[VFS_VNODE_CAPACITY]; /* 0 = end; 1..VNODE_CAPACITY = slot+1 */
    union vfs_waiter
        waiters[VFS_PROCESS_CAPACITY];
    struct vfs_pipe pipes[VFS_PIPE_CAPACITY];
    struct vfs_pty ptys[VFS_PTY_CAPACITY];
    struct vfs_flock_entry locks[VFS_LOCK_CAPACITY];
    struct vfs_socket sockets[VFS_SOCKET_CAPACITY];
    struct vfs_mount mounts[VFS_MOUNT_CAPACITY];
    struct vfs_tmpfs_state tmpfs;
    struct vfs_loop_dev loops[VFS_LOOP_CAPACITY];
    struct vfs_crypt_dev crypts[VFS_CRYPT_CAPACITY];
    struct vfs_vdisk_dev vdisks[VFS_VDISK_CAPACITY];
    struct vfs_part_dev parts[VFS_PART_CAPACITY];
    struct vfs_mfs_blk_vol mfs_vols[VFS_MFS_BLK_CAPACITY];
#if MICROS_VFS_BUILTIN_SECONDARY_FS
    struct vfs_9p_vol p9_vols[VFS_9P_CAPACITY];
    struct vfs_vfat_vol vfat_vols[VFS_VFAT_CAPACITY];
    struct vfs_ext2_vol ext2_vols[VFS_EXT2_CAPACITY];
#endif
    uint8_t userfs_mount_mask;
    uint8_t userfs_pad[3];
    struct vfs_userfs_slot userfs_slots[USERFS_SLOT_MAX];
    struct vfs_userfs_txn_meta userfs_txns[USERFS_TXN_POOL_CAP];
    struct vfs_userfs_handle userfs_handles[VFS_USERFS_HANDLE_CAP];
    struct vfs_userfs_cwd userfs_cwds[VFS_USERFS_CWD_CAP];
    _Alignas(4096) uint8_t client_page[VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t backend_page[VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t tty_page[VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t async_pages[VFS_ASYNC_MFS_SLOTS][VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t
        spawn_request_bytes[SPAWN_REQUEST_SIZE_MAX];
    _Alignas(4096) uint8_t
        spawn_executable_bytes[
            SPAWN_APP_EXECUTABLE_SIZE_MAX
        ];
};

struct vfs_request {
    uint32_t type;
    uint32_t version;
    uint32_t flags;
    endpoint_t source;
    uint64_t reply_token;
    uint32_t descriptor;
    uint32_t target_descriptor;
    uint32_t command;
    uint32_t argument;
    grant_t grant;
    uint64_t grant_offset;
    uint64_t read_deadline;
    uint8_t read_interval;
    int64_t seek_offset;
    int64_t lock_length;
    uint32_t count;
    uint32_t path_length;
    uint32_t open_flags;
    uint32_t mode;
    uint32_t dirfd;
    uint32_t dirfd2;
    uint64_t atime_ns;
    uint64_t mtime_ns;
};

struct vfs_result_action {
    bool active;
    uint64_t reply_token;
    uint32_t request_type;
    enum vfs_result result;
    uint32_t descriptor;
    uint32_t mode;
    uint64_t transferred_count;
    uint64_t position;
    uint32_t uid;
    uint32_t gid;
};

struct vfs_control_request {
    uint32_t version;
    enum vfs_control_command command;
    endpoint_t source;
    uint64_t reply_token;
    uint64_t lifecycle_token;
    uint64_t image_token;
    uint64_t descriptor_token;
    uint64_t semantic_pid;
    uint64_t extra;
    endpoint_t parent_endpoint;
    grant_t request_grant;
    uint32_t request_size;
    bool trusted_init;
    endpoint_t child_endpoint;
};

struct vfs_control_result_action {
    bool active;
    uint64_t reply_token;
    enum vfs_control_command command;
    enum vfs_control_result result;
    uint64_t image_token;
    grant_t executable_grant;
    uint32_t executable_size;
    grant_t request_grant;
    uint32_t request_size;
    uint64_t descriptor_token;
    uint64_t rewritten_stack;
    uint64_t signal_events;
};

struct vfs_ramfs_request {
    enum vfs_ramfs_operation operation;
    uint64_t node;
    uint64_t start;
    uint64_t root;
    uint64_t file_offset;
    uint64_t cursor;
    uint64_t grant_offset;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t attr_mask;
    uint64_t atime_ns;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    grant_t grant;
    uint32_t length;
    uint32_t count;
    const uint8_t *path; /* VFS-owned lookup bytes for component lookup. */
    uint8_t *direct_buf; /* Direct VFS buffer for in-memory tmpfs I/O without kernel grants. */
    uint64_t file_size; /* Cached vnode size for MFS transfers. */
    bool lookup_final_symlink; /* Terminal existence check, without traversal. */
};

struct vfs_ramfs_response {
    enum ramfs_result result;
    uint64_t node;
    uint64_t file_size;
    uint64_t position;
    uint32_t count;
    uint32_t mode;
    /* MFS errors with no RAMFS equivalent use STATE plus this result. */
    enum vfs_result failure;
};


struct vfs_tty_request {
    enum vfs_tty_operation operation;
    uint32_t flags;
    grant_t grant;
    uint64_t request_id;
    uint64_t count;
    uint64_t deadline;
    uint8_t interval;
};

struct vfs_tty_response {
    enum tty_result result;
    uint32_t read_timing;
    uint64_t request_id;
    uint64_t transferred_count;
    uint64_t deadline;
};

typedef enum vfs_client_result
(*vfs_client_validate_fn)(
    void *context,
    endpoint_t endpoint,
    grant_t grant,
    uint64_t offset,
    size_t length,
    uint32_t permission
);

typedef enum vfs_client_result
(*vfs_client_copy_fn)(
    void *context,
    enum vfs_client_direction direction,
    endpoint_t endpoint,
    grant_t grant,
    uint64_t offset,
    uint8_t *local,
    size_t length
);

typedef enum vfs_backend_grant_result
(*vfs_backend_grant_create_fn)(
    void *context,
    endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    grant_t *grant
);

typedef enum vfs_backend_status
(*vfs_backend_grant_revoke_fn)(
    void *context,
    grant_t grant
);

typedef enum vfs_backend_status
(*vfs_ramfs_call_fn)(
    void *context,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
);

typedef enum vfs_backend_status
(*vfs_tty_call_fn)(
    void *context,
    const struct vfs_tty_request *request,
    struct vfs_tty_response *response
);

struct vfs_control_plane_status {
    bool ds_online;
    bool sched_online;
    bool rs_online;
    endpoint_t sched_endpoint;
    endpoint_t rs_endpoint;
    uint64_t sched_load_samples;
    uint64_t sched_load_runnable;
    uint32_t rs_managed_count;
    uint32_t rs_service_count;
    const struct rs_service_info *rs_services;
};

struct vfs_io {
    vfs_client_validate_fn client_validate;
    vfs_client_copy_fn client_copy;
    vfs_backend_grant_create_fn backend_grant_create;
    vfs_backend_grant_revoke_fn backend_grant_revoke;
    vfs_ramfs_call_fn ramfs_call;
    vfs_tty_call_fn tty_call;
    bool (*file_exit)(void *context, endpoint_t application);
    bool (*file_pending)(void *context, endpoint_t application);
    bool (*notify_pm)(void *context, uint64_t events);
    enum vfs_backend_status (*reply_application)(
        void *context, const struct vfs_result_action *result
    );
    bool (*vm_authorize_shared)(
        void *context, endpoint_t caller, uint64_t backing_key,
        uint32_t max_prot, uint32_t auth_flags
    );
    bool (*vm_populate_shared)(
        void *context, endpoint_t caller, uint64_t virtual_address,
        grant_t grant, uint32_t flags, uint64_t backing_key,
        uint64_t file_page_index, int32_t *vm_result
    );
    bool (*vm_pcache)(
        void *context, uint32_t op, grant_t grant, uint32_t slice_desc,
        uint64_t backing_key, uint64_t page_index, int32_t *vm_result
    );
    bool (*net_call)(void *context, struct ipc_message *message);
    endpoint_t (*net_refresh_endpoint)(void *context, bool force_refresh);
    bool (*query_control_plane)(
        void *context, struct vfs_control_plane_status *out
    );
    bool (*query_net_info)(
        void *context, struct net_info_snapshot *out
    );
    bool (*query_net_routes)(
        void *context, struct net_route_snapshot *out
    );
    bool (*query_net_fw)(
        void *context, struct net_fw_snapshot *out
    );
    bool (*query_net_conntrack)(
        void *context, struct net_conntrack_snapshot *out
    );
    bool (*query_net_wg)(
        void *context, struct net_wg_snapshot *out
    );
    bool (*query_net_info_ns)(
        void *context, uint8_t caller_ns, struct net_info_snapshot *out
    );
    bool (*query_net_routes_ns)(
        void *context, uint8_t caller_ns, struct net_route_snapshot *out
    );
    bool (*query_net_routes6_ns)(
        void *context, uint8_t caller_ns, struct net_route6_snapshot *out
    );
    bool (*query_net_fw_ns)(
        void *context, uint8_t caller_ns, struct net_fw_snapshot *out
    );
    bool (*query_net_conntrack_ns)(
        void *context, uint8_t caller_ns, struct net_conntrack_snapshot *out
    );
    bool (*query_net_netns)(
        void *context, uint8_t caller_ns, struct net_netns_snapshot *out
    );
    bool (*query_net_nat)(
        void *context, uint8_t caller_ns, struct net_nat_snapshot *out
    );
    bool (*query_net_bridge)(
        void *context, uint8_t caller_ns, struct net_bridge_snapshot *out
    );
    enum vfs_result (*net_config)(
        void *context, const struct net_config_req *req, uint32_t *val_out
    );
    bool (*query_perf_snapshot)(
        void *context, struct perf_snapshot *out
    );
    bool (*query_lockstat)(
        void *context, struct lockstat_snapshot *out
    );
    enum vfs_result (*perf_control)(
        void *context, const struct perf_control_req *req
    );
    bool (*drain_perf_samples)(
        void *context, uint32_t max_samples, struct perf_sample_batch *out
    );
    bool (*query_vm_stats)(
        void *context, struct vm_stats_snapshot *out
    );
    bool (*query_vm_maps)(
        void *context, endpoint_t target, struct vm_maps_snapshot *out
    );
    enum vfs_result (*vm_aslr_ctl)(
        void *context, uint32_t op, uint32_t mode, uint32_t *mode_out
    );
    enum vfs_result (*vm_swap_ctl)(
        void *context, uint32_t op, const struct vm_swap_chunk_desc *chunk,
        uint32_t arg, uint32_t *val_out
    );
    bool (*query_platform_info)(
        void *context, struct platform_snapshot *out
    );
    bool (*read_hw_entropy)(
        void *context, uint8_t *buf, size_t len
    );
    bool (*p9_info)(
        void *context, uint32_t device_index, struct p9_device_info *out
    );
    bool (*p9_transact)(
        void *context, uint32_t device_index,
        const uint8_t *tx, uint32_t tx_len,
        uint8_t *rx, uint32_t rx_cap, uint32_t *rx_len_out
    );
    bool (*blk_info)(
        void *context, uint32_t device_index, struct platform_blk_info *out
    );
    bool (*blk_transfer)(
        void *context, uint32_t device_index, uint32_t direction,
        uint64_t lba, uint32_t sector_count, uint8_t *buf
    );
    bool (*blk_flush)(
        void *context, uint32_t device_index
    );
    bool (*rng_driver_op)(
        void *context, uint32_t op, endpoint_t caller_ep,
        uint8_t *buf, size_t len, uint32_t *need_out
    );
    bool (*tty_refresh_endpoint)(
        void *context, endpoint_t observed_source
    );
    enum vfs_result (*service_ctl)(
        void *context, uint32_t target
    );
    enum vfs_backend_status (*mfs_send_async)(
        void *context,
        const struct vfs_ramfs_request *request,
        uint32_t async_id
    );
    enum vfs_backend_status (*mfs_drain_async)(
        void *context
    );
    void *context;
};

enum vfs_core_error vfs_state_initialize(
    struct vfs_state *state,
    endpoint_t self_endpoint,
    endpoint_t vm_endpoint,
    endpoint_t pm_endpoint,
    endpoint_t ramfs_endpoint,
    endpoint_t tty_endpoint
);

/* Application calls handled by the portable core. */
bool vfs_application_type_is_known(uint32_t type);

enum vfs_core_error vfs_state_validate(
    const struct vfs_state *state
);

enum vfs_core_error vfs_mount(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_attach_console(
    struct vfs_state *state,
    endpoint_t endpoint,
    uint16_t root_vnode,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_share_descriptor(
    struct vfs_state *state,
    endpoint_t source_endpoint,
    uint32_t source_descriptor,
    endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_detach(
    struct vfs_state *state,
    endpoint_t endpoint,
    const struct vfs_io *io,
    enum vfs_trusted_result *result
);

enum vfs_core_error vfs_handle_request(
    struct vfs_state *state,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_handle_control(
    struct vfs_state *state,
    const struct vfs_control_request *request,
    const struct vfs_io *io,
    struct vfs_control_result_action *action
);

enum vfs_core_error vfs_handle_tty_notification(
    struct vfs_state *state,
    uint64_t events,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_handle_mfs_async_result(
    struct vfs_state *state,
    uint32_t async_id,
    uint32_t request_type,
    const struct vfs_ramfs_response *response,
    const struct vfs_io *io,
    struct vfs_result_action *action
);

enum vfs_core_error vfs_abort_all_mfs_async(
    struct vfs_state *state,
    const struct vfs_io *io
);

size_t vfs_find_active_tty_pending(
    const struct vfs_state *state
);

bool vfs_endpoint_has_any_pending(
    const struct vfs_state *state,
    endpoint_t endpoint
);

enum vfs_core_error vfs_console_pump_queued(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_handle_net_notification(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_reset_net_sockets(
    struct vfs_state *state,
    const struct vfs_io *io
);

enum vfs_core_error vfs_handle_net_endpoint_rotated(
    struct vfs_state *state,
    endpoint_t new_endpoint,
    const struct vfs_io *io
);

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum vfs_core_error vfs_begin_test_drain(
    struct vfs_state *state,
    endpoint_t endpoint,
    uint64_t reply_token,
    const struct vfs_io *io,
    struct vfs_result_action *action
);
#endif

#endif
