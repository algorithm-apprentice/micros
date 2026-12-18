#ifndef MICROS_SERVERS_VFS_CORE_H
#define MICROS_SERVERS_VFS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/tty/tty_ldisc.h"
#include "micros/blk.h"
#include "micros/blk_crypt.h"
#include "micros/blk_part.h"
#include "micros/container.h"
#include "micros/endpoint.h"
#include "micros/ext2.h"
#include "micros/fat32.h"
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
    MICROS_VFS_PROCESS_CAPACITY = MICROS_PROCESS_CAPACITY,
    MICROS_VFS_DESCRIPTOR_CAPACITY = 32,
    MICROS_VFS_OPEN_FILE_CAPACITY =
        MICROS_VFS_PROCESS_CAPACITY * MICROS_VFS_DESCRIPTOR_CAPACITY,
    MICROS_VFS_VNODE_CAPACITY = 512,
    MICROS_VFS_VNODE_HASH_BUCKETS = 1024,
    MICROS_VFS_BACKEND_REFERENCE_THRESHOLD = 256,
    MICROS_VFS_PENDING_OPERATION_CAPACITY = 1,
    MICROS_VFS_PIPE_CAPACITY = 16,
    MICROS_VFS_LOCK_CAPACITY = 128,
    MICROS_VFS_PTY_OUTPUT_CAPACITY = 512,
    MICROS_VFS_SOCKET_CAPACITY = 32,
    MICROS_VFS_SOCKET_BUF_SIZE = 2048,
    MICROS_VFS_SOCKET_DGRAM_MAX = 8,
    MICROS_VFS_SOCKET_RIGHTS_MAX = 8,
    MICROS_VFS_SOCKET_BACKLOG_MAX = 8,
    MICROS_VFS_MOUNT_CAPACITY = 16,
    MICROS_VFS_TMPFS_CAPACITY = 4,
    MICROS_VFS_TMPFS_INODE_CAPACITY = 128,
    MICROS_VFS_TMPFS_DIRENT_CAPACITY = 256,
    MICROS_VFS_TMPFS_BLOCK_CAPACITY = 128,
    MICROS_VFS_TMPFS_DIRECT_BLOCKS = 32,
    MICROS_VFS_TMPFS_DEFAULT_BYTES = 65536,
    MICROS_VFS_UNVEIL_ENTRY_CAPACITY = 128,
    MICROS_VFS_UNVEIL_PER_PROC_MAX = 16,
    MICROS_VFS_UNVEIL_NAME_CAP = 48,
    MICROS_VFS_9P_CAPACITY = 2,
    MICROS_VFS_9P_NODE_CAPACITY = 64,
    MICROS_VFS_VDISK_CAPACITY = MICROS_PLATFORM_MAX_BLK_DEVICES,
    MICROS_VFS_PART_CAPACITY = 16,
    MICROS_VFS_VFAT_CAPACITY = 2,
    MICROS_VFS_VFAT_NODE_CAPACITY = 64,
    MICROS_VFS_EXT2_CAPACITY = 2,
};
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
#define MICROS_VFS_TEST_MESSAGE_DRAIN UINT32_C(0x0004ff01)
#endif

enum micros_vfs_core_error {
    MICROS_VFS_CORE_OK = 0,
    MICROS_VFS_CORE_ERROR_ARGUMENT,
    MICROS_VFS_CORE_ERROR_INVARIANT,
};

enum micros_vfs_phase {
    MICROS_VFS_PHASE_UNINITIALIZED = 0,
    MICROS_VFS_PHASE_READY_UNMOUNTED,
    MICROS_VFS_PHASE_MOUNTED,
};

enum micros_vfs_process_state {
    MICROS_VFS_PROCESS_FREE = 0,
    MICROS_VFS_PROCESS_ACTIVE,
};

enum micros_vfs_open_file_state {
    MICROS_VFS_OPEN_FILE_FREE = 0,
    MICROS_VFS_OPEN_FILE_ACTIVE,
};

enum micros_vfs_vnode_state {
    MICROS_VFS_VNODE_FREE = 0,
    MICROS_VFS_VNODE_ACTIVE,
};

enum micros_vfs_object_kind {
    MICROS_VFS_OBJECT_NONE = 0,
    MICROS_VFS_OBJECT_RAMFS,
    MICROS_VFS_OBJECT_CONSOLE,
    MICROS_VFS_OBJECT_PIPE,
    MICROS_VFS_OBJECT_PTY_MASTER,
    MICROS_VFS_OBJECT_PTY_SLAVE,
    MICROS_VFS_OBJECT_SOCKET,
    MICROS_VFS_OBJECT_CHARDEV,
    MICROS_VFS_OBJECT_VIRTUAL,
};

enum micros_vfs_virtual_id {
    MICROS_VFS_DEV_NULL = 1,
    MICROS_VFS_DEV_ZERO = 2,
    MICROS_VFS_DEV_FULL = 3,
    MICROS_VFS_DEV_URANDOM = 4,
    MICROS_VFS_DEV_RANDOM = 5,

    MICROS_VFS_VIRT_DEV_DIR = 0x0001,
    MICROS_VFS_VIRT_DEV_PTS_DIR = 0x0002,
    MICROS_VFS_VIRT_DEV_MAPPER_DIR = 0x0003,
    MICROS_VFS_VIRT_PROC_DIR = 0x0010,
    MICROS_VFS_VIRT_PROC_VERSION = 0x0011,
    MICROS_VFS_VIRT_PROC_MOUNTS = 0x0012,
    MICROS_VFS_VIRT_PROC_UPTIME = 0x0013,
    MICROS_VFS_VIRT_PROC_CPUINFO = 0x0014,
    MICROS_VFS_VIRT_PROC_MEMINFO = 0x0015,
    MICROS_VFS_VIRT_PROC_SELF = 0x0016,
    MICROS_VFS_VIRT_PROC_SERVICES = 0x0017,
    MICROS_VFS_VIRT_PROC_NET_DIR = 0x0018,
    MICROS_VFS_VIRT_PROC_NET_DEV = 0x0019,
    MICROS_VFS_VIRT_PROC_NET_TCP = 0x001a,
    MICROS_VFS_VIRT_PROC_NET_UDP = 0x001b,
    MICROS_VFS_VIRT_PROC_NET_ARP = 0x001c,
    MICROS_VFS_VIRT_PROC_NET_ROUTE = 0x001d,
    MICROS_VFS_VIRT_PROC_NET_FW = 0x001e,
    MICROS_VFS_VIRT_PROC_NET_CONNTRACK = 0x001f,
    MICROS_VFS_VIRT_PROC_NET_CTL = 0x0020,
    MICROS_VFS_VIRT_PROC_STAT = 0x0021,
    MICROS_VFS_VIRT_PROC_VMSTAT = 0x0022,
    MICROS_VFS_VIRT_PROC_PERF_DIR = 0x0023,
    MICROS_VFS_VIRT_PROC_PERF_STAT = 0x0024,
    MICROS_VFS_VIRT_PROC_PERF_SAMPLES = 0x0025,
    MICROS_VFS_VIRT_PROC_PERF_CTL = 0x0026,
    MICROS_VFS_VIRT_PROC_SYS_DIR = 0x0027,
    MICROS_VFS_VIRT_PROC_SYS_KERNEL_DIR = 0x0028,
    MICROS_VFS_VIRT_PROC_SYS_ASLR = 0x0029,
    MICROS_VFS_VIRT_PROC_NET_WG = 0x002a,
    MICROS_VFS_VIRT_PROC_SWAPS = 0x002b,
    MICROS_VFS_VIRT_PROC_SYS_VM_DIR = 0x002c,
    MICROS_VFS_VIRT_PROC_SYS_VM_RECLAIM = 0x002d,
    MICROS_VFS_VIRT_PROC_SYS_HOSTNAME = 0x002e,
    MICROS_VFS_VIRT_PROC_CGROUPS = 0x002f,
    MICROS_VFS_VIRT_PROC_LOCKSTAT = 0x0030,
    MICROS_VFS_VIRT_PROC_BLK = 0x0031,
    MICROS_VFS_VIRT_PROC_NET_NETNS = 0x0032,
    MICROS_VFS_VIRT_PROC_NET_NAT = 0x0033,
    MICROS_VFS_VIRT_PROC_NET_BRIDGE = 0x0034,
    MICROS_VFS_VIRT_PROC_NET_ROUTE6 = 0x0035,
    MICROS_VFS_VIRT_PROC_PLATFORM = 0x0036,
    MICROS_VFS_VIRT_PROC_RNG_DRIVER = 0x0037,
    MICROS_VFS_VIRT_PROC_SERVICE_CTL = 0x0038,
};

enum micros_vfs_service_ctl_target {
    MICROS_VFS_SVC_CTL_CRASH_BLK = 1,
    MICROS_VFS_SVC_CTL_CRASH_TTY = 2,
    MICROS_VFS_SVC_CTL_CRASH_MFS = 3,
    MICROS_VFS_SVC_CTL_CRASH_NET = 4,
    MICROS_VFS_SVC_CTL_CRASH_SCHED = 5,
};

enum micros_vfs_rng_driver_op {
    MICROS_VFS_RNG_DRV_AUTH = 1,
    MICROS_VFS_RNG_DRV_FEED = 2,
    MICROS_VFS_RNG_DRV_NEED = 3,
    MICROS_VFS_RNG_DRV_DETACH = 4,
};

enum micros_vfs_virt_subkind {
    MICROS_VFS_VIRT_SUB_NONE = 0,
    MICROS_VFS_VIRT_SUB_PID_DIR = 1,
    MICROS_VFS_VIRT_SUB_PID_STATUS = 2,
    MICROS_VFS_VIRT_SUB_PID_LIMITS = 3,
    MICROS_VFS_VIRT_SUB_PID_MAPS = 4,
    MICROS_VFS_VIRT_SUB_PID_NS = 5,
    MICROS_VFS_VIRT_SUB_PID_CGROUP = 6,
    MICROS_VFS_VIRT_SUB_LOOP = 7,
    MICROS_VFS_VIRT_SUB_CRYPT = 8,
    MICROS_VFS_VIRT_SUB_VDISK = 9,
    MICROS_VFS_VIRT_SUB_PART = 10,
};

enum micros_vfs_pending_state {
    MICROS_VFS_PENDING_NONE = 0,
    MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION,
    MICROS_VFS_PENDING_TTY_WRITE_WAIT_COMPLETION = 3,
    MICROS_VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT,
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    MICROS_VFS_PENDING_TTY_TEST_DRAIN_WAIT_WRITABLE = 6,
#endif
};

enum micros_vfs_page_owner {
    MICROS_VFS_PAGE_FREE = 0,
    MICROS_VFS_PAGE_SYNCHRONOUS,
    MICROS_VFS_PAGE_TTY_READ,
    MICROS_VFS_PAGE_TTY_WRITE,
};

enum micros_vfs_spawn_phase {
    MICROS_VFS_SPAWN_IDLE = 0,
    MICROS_VFS_SPAWN_IMAGE_PREPARED,
    MICROS_VFS_SPAWN_DESCRIPTORS_PREPARED,
    MICROS_VFS_SPAWN_HIDDEN_COMMITTED,
};

enum micros_vfs_client_direction {
    MICROS_VFS_CLIENT_FROM_APPLICATION = 0,
    MICROS_VFS_CLIENT_TO_APPLICATION,
};

enum micros_vfs_client_result {
    MICROS_VFS_CLIENT_OK = 0,
    MICROS_VFS_CLIENT_REJECTED,
    MICROS_VFS_CLIENT_INVARIANT,
};

enum micros_vfs_backend_grant_result {
    MICROS_VFS_BACKEND_GRANT_OK = 0,
    MICROS_VFS_BACKEND_GRANT_CAPACITY,
    MICROS_VFS_BACKEND_GRANT_DEAD_ENDPOINT,
    MICROS_VFS_BACKEND_GRANT_INVARIANT,
};

enum micros_vfs_backend_status {
    MICROS_VFS_BACKEND_OK = 0,
    MICROS_VFS_BACKEND_INVARIANT,
};

enum micros_vfs_ramfs_operation {
    MICROS_VFS_RAMFS_MOUNT = 1,
    MICROS_VFS_RAMFS_LOOKUP,
    MICROS_VFS_RAMFS_CREATE,
    MICROS_VFS_RAMFS_MKDIR,
    MICROS_VFS_RAMFS_READ,
    MICROS_VFS_RAMFS_WRITE,
    MICROS_VFS_RAMFS_GETDENTS,
    MICROS_VFS_RAMFS_PUTNODE,
    MICROS_VFS_RAMFS_UNLINK,
    MICROS_VFS_RAMFS_RMDIR,
    MICROS_VFS_RAMFS_RENAME,
    MICROS_VFS_RAMFS_LINK,
    MICROS_VFS_RAMFS_TRUNCATE,
    MICROS_VFS_RAMFS_MKFIFO,
    MICROS_VFS_RAMFS_FSYNC,
    MICROS_VFS_RAMFS_SETATTR,
    MICROS_VFS_RAMFS_SYMLINK,
    MICROS_VFS_RAMFS_READLINK,
    MICROS_VFS_RAMFS_MKSOCK,
    MICROS_VFS_RAMFS_UNMOUNT,
    MICROS_VFS_RAMFS_STATVFS,
    MICROS_VFS_RAMFS_STAT_META,
    MICROS_VFS_RAMFS_SWAP_MAP,
    MICROS_VFS_RAMFS_SWAP_UNPIN,
};

enum micros_vfs_tty_operation {
    MICROS_VFS_TTY_SUBMIT_READ = 1,
    MICROS_VFS_TTY_SUBMIT_WRITE,
    MICROS_VFS_TTY_CANCEL,
    MICROS_VFS_TTY_COLLECT,
    MICROS_VFS_TTY_GET_TERMIOS,
    MICROS_VFS_TTY_SET_TERMIOS,
    MICROS_VFS_TTY_FLUSH,
    MICROS_VFS_TTY_GET_WINSIZE,
    MICROS_VFS_TTY_SET_WINSIZE,
    MICROS_VFS_TTY_DRAIN,
    MICROS_VFS_TTY_FLOW,
    MICROS_VFS_TTY_CLOCK,
    MICROS_VFS_TTY_POLL,
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    MICROS_VFS_TTY_TEST_DRAIN,
#endif
};

enum micros_vfs_trusted_result {
    MICROS_VFS_TRUSTED_OK = 0,
    MICROS_VFS_TRUSTED_NO_SPACE,
    MICROS_VFS_TRUSTED_EXISTS,
    MICROS_VFS_TRUSTED_NOT_FOUND,
    MICROS_VFS_TRUSTED_BUSY,
    MICROS_VFS_TRUSTED_PENDING,
};

enum micros_vfs_waiter_kind {
    MICROS_VFS_WAITER_NONE = 0,
    MICROS_VFS_WAITER_PIPE = 1,
    MICROS_VFS_WAITER_PTY = 2,
    MICROS_VFS_WAITER_BG_JOB = 3,
    MICROS_VFS_WAITER_FLOCK = 4,
    MICROS_VFS_WAITER_POLL = 5,
    MICROS_VFS_WAITER_SOCKET = 6,
};

#define MICROS_VFS_TMPFS_NODE_TAG UINT64_C(0x8000000000000000)

#define MICROS_VFS_MAP_PIN_WRITABLE UINT16_C(0x8000)
#define MICROS_VFS_MAP_PIN_MOUNT_SHIFT 11U
#define MICROS_VFS_MAP_PIN_MOUNT_MASK UINT16_C(0x7800)
#define MICROS_VFS_MAP_PIN_VNODE_MASK UINT16_C(0x07ff)

_Static_assert(
    MICROS_VFS_VNODE_CAPACITY <= MICROS_VFS_MAP_PIN_VNODE_MASK,
    "vnode refs must fit in map_pin vnode bits"
);
_Static_assert(
    MICROS_VFS_MOUNT_CAPACITY <= 16,
    "mount ids must fit in 4 map_pin bits"
);

enum micros_vfs_mount_kind {
    MICROS_VFS_MOUNT_KIND_FREE = 0,
    MICROS_VFS_MOUNT_KIND_ROOT = 1,
    MICROS_VFS_MOUNT_KIND_TMPFS = 2,
    MICROS_VFS_MOUNT_KIND_BIND = 3,
    MICROS_VFS_MOUNT_KIND_MFS_BLK = 4,
    MICROS_VFS_MOUNT_KIND_9P = 5,
    MICROS_VFS_MOUNT_KIND_VFAT = 6,
    MICROS_VFS_MOUNT_KIND_EXT2 = 7,
};

enum micros_vfs_blk_dev_kind {
    MICROS_VFS_BLK_DEV_NONE = 0,
    MICROS_VFS_BLK_DEV_LOOP = 1,
    MICROS_VFS_BLK_DEV_CRYPT = 2,
    MICROS_VFS_BLK_DEV_VDISK = 3,
    MICROS_VFS_BLK_DEV_PART = 4,
};

struct micros_vfs_mount {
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

_Static_assert(sizeof(struct micros_vfs_mount) == 128, "mount entry stays bounded");

struct micros_vfs_container_proc {
    uint64_t ns_pid;
    uint8_t mnt_ns;
    uint8_t pid_ns;
    uint8_t uts_ns;
    uint8_t cgroup_id;
    uint8_t net_ns;
    uint8_t reserved[3];
};

struct micros_vfs_cgroup_view {
    uint8_t in_use;
    uint8_t pids_current;
    uint16_t pids_max;
    uint16_t cpu_weight;
    uint16_t reserved;
    uint32_t memory_max_pages;
    char name[24];
};

_Static_assert(sizeof(struct micros_vfs_container_proc) == 16, "container_proc stays compact");
_Static_assert(sizeof(struct micros_vfs_cgroup_view) == 36, "cgroup_view stays compact");

struct micros_vfs_tmpfs_instance {
    uint8_t in_use;
    uint8_t mount_id;
    uint16_t root_ino;
    uint16_t used_blocks;
    uint16_t max_blocks;
    uint16_t used_inodes;
    uint16_t reserved;
    uint32_t generation_counter;
};

struct micros_vfs_tmpfs_inode {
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
    uint8_t blocks[MICROS_VFS_TMPFS_DIRECT_BLOCKS];
};

struct micros_vfs_tmpfs_dirent {
    uint16_t parent_ino;
    uint16_t child_ino;
    uint8_t in_use;
    uint8_t fs_slot;
    uint8_t name_len;
    uint8_t reserved;
    uint8_t name[MICROS_VFS_NAME_MAX];
};

struct micros_vfs_tmpfs_state {
    struct micros_vfs_tmpfs_instance instances[MICROS_VFS_TMPFS_CAPACITY];
    struct micros_vfs_tmpfs_inode inodes[MICROS_VFS_TMPFS_INODE_CAPACITY];
    struct micros_vfs_tmpfs_dirent dirents[MICROS_VFS_TMPFS_DIRENT_CAPACITY];
    uint8_t block_used[MICROS_VFS_TMPFS_BLOCK_CAPACITY];
    _Alignas(4096) uint8_t data_blocks[MICROS_VFS_TMPFS_BLOCK_CAPACITY][MICROS_VFS_TRANSFER_MAX];
};

struct micros_vfs_process_record {
    enum micros_vfs_process_state state;
    micros_endpoint_t endpoint;
    uint16_t root_vnode;
    uint16_t working_directory_vnode;
    uint16_t descriptors[MICROS_VFS_DESCRIPTOR_CAPACITY];
    uint16_t map_pins[MICROS_VFS_MAP_PIN_CAPACITY];
    uint8_t descriptor_flags[MICROS_VFS_DESCRIPTOR_CAPACITY];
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
    uint32_t groups[MICROS_CRED_GROUPS_MAX];
};

struct micros_vfs_rlimit_pair {
    uint64_t cur;
    uint64_t max;
};

enum micros_vfs_unveil_kind {
    MICROS_VFS_UNVEIL_KIND_FREE = 0,
    MICROS_VFS_UNVEIL_KIND_DIR_NODE = 1,
    MICROS_VFS_UNVEIL_KIND_PARENT_NAME = 2,
    MICROS_VFS_UNVEIL_KIND_VIRTUAL_PREFIX = 3,
};

struct micros_vfs_sandbox_state {
    uint32_t flags;
    uint32_t promises;
    uint32_t exec_promises;
    uint8_t kill_pending;
    uint8_t killed;
    uint16_t unveil_count;
};

struct micros_vfs_unveil_entry {
    uint64_t node;
    uint8_t in_use;
    uint8_t kind;
    uint8_t mount_id;
    uint8_t perms;
    uint16_t owner_slot;
    uint16_t name_len;
    char name[MICROS_VFS_UNVEIL_NAME_CAP];
};

_Static_assert(
    sizeof(struct micros_vfs_sandbox_state) == 16,
    "micros_vfs_sandbox_state must stay compact"
);
_Static_assert(
    sizeof(struct micros_vfs_unveil_entry) == 64,
    "micros_vfs_unveil_entry must stay compact"
);

_Static_assert(
    sizeof(struct micros_vfs_process_record) == 216,
    "micros_vfs_process_record must remain tightly packed without unnamed padding"
);

struct micros_vfs_open_file {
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
        micros_endpoint_t proc_endpoint;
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

#define MICROS_VFS_VIRT_FLAG_EOF         UINT8_C(0x01)
#define MICROS_VFS_OPEN_FLAG_UNVEIL_EXEC UINT8_C(0x02)

_Static_assert(
    sizeof(struct micros_vfs_open_file) == 24,
    "micros_vfs_open_file must remain tightly packed without unnamed padding"
);

struct micros_vfs_vnode {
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
    sizeof(struct micros_vfs_vnode) == 40,
    "micros_vfs_vnode must remain tightly packed without unnamed padding"
);

struct micros_vfs_pending_operation {
    enum micros_vfs_pending_state state;
    uint16_t process_slot;
    uint16_t descriptor;
    uint16_t open_file;
    uint16_t reserved;
    micros_endpoint_t endpoint;
    uint64_t reply_token;
    micros_grant_t application_grant;
    micros_grant_t tty_grant;
    uint64_t application_offset;
    uint64_t count;
    uint64_t request_id;
};

struct micros_vfs_spawn_transaction {
    enum micros_vfs_spawn_phase phase;
    bool trusted_init;
    uint8_t descriptor_action_count;
    uint8_t child_root_mount_id;
    uint8_t child_cwd_mount_id;
    micros_endpoint_t parent_endpoint;
    uint32_t request_size;
    uint32_t executable_size;
    uint16_t executable_vnode;
    uint8_t exec_mount_id;
    uint8_t reserved1;
    micros_grant_t executable_grant;
    micros_grant_t request_grant;
    uint64_t pm_spawn_token;
    uint64_t image_token;
    uint64_t semantic_pid;
    uint64_t descriptor_token;
    uint16_t child_root_vnode;
    uint16_t child_working_directory_vnode;
    uint16_t child_descriptors[MICROS_VFS_DESCRIPTOR_CAPACITY];
    micros_endpoint_t child_endpoint;
    struct micros_spawn_descriptor_action
        descriptor_actions[MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY];
};

struct micros_vfs_pipe {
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
    uint8_t bytes[MICROS_VFS_PIPE_BUF];
};

struct micros_vfs_pipe_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    micros_endpoint_t endpoint;
    micros_grant_t grant;
    uint32_t count;
    uint32_t type;
    uint16_t pipe;
    uint16_t descriptor;
    uint16_t previous;
    uint16_t next;
};

enum micros_vfs_pty_queue {
    MICROS_VFS_PTY_MASTER_READ = 0,
    MICROS_VFS_PTY_MASTER_WRITE,
    MICROS_VFS_PTY_SLAVE_READ,
    MICROS_VFS_PTY_SLAVE_WRITE,
    MICROS_VFS_PTY_QUEUE_COUNT,
};

struct micros_vfs_pty {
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
    uint16_t first_waiter[MICROS_VFS_PTY_QUEUE_COUNT];
    uint16_t last_waiter[MICROS_VFS_PTY_QUEUE_COUNT];
    uint16_t output_head;
    uint16_t output_count;
    uint64_t tick_base;
    struct micros_tty_ldisc line;
    uint32_t input_tick_delta[MICROS_TTY_LDISC_INPUT_CAPACITY];
    uint8_t output[MICROS_VFS_PTY_OUTPUT_CAPACITY];
};

struct micros_vfs_pty_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    uint64_t admitted_at;
    micros_endpoint_t endpoint;
    micros_grant_t grant;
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

struct micros_vfs_bg_job {
    uint64_t grant_offset;
    micros_grant_t grant;
    uint32_t count;
    uint32_t command;
    uint32_t type;
    uint16_t descriptor;
    uint16_t pty; /* 0 for console; 1..MICROS_VFS_PTY_CAPACITY for PTY slave. */
    bool is_ttou;
    uint8_t reserved[3];
};

struct micros_vfs_flock_entry {
    uint64_t start;
    uint64_t end; /* Inclusive end byte offset (INT64_MAX represents to-EOF). */
    uint16_t vnode; /* 0 = free; 1..MICROS_VFS_VNODE_CAPACITY. */
    uint16_t owner_slot; /* 1..PROCESS_CAPACITY if !is_ofd; 1..OPEN_FILE_CAPACITY if is_ofd. */
    uint8_t lock_type; /* MICROS_VFS_LOCK_RD or MICROS_VFS_LOCK_WR. */
    uint8_t is_ofd; /* 0 = process-associated lock; 1 = open file description lock. */
    uint8_t reserved[2];
};

_Static_assert(sizeof(struct micros_vfs_flock_entry) == 24, "flock entry stays bounded");

struct micros_vfs_lock_waiter {
    uint64_t reply_token;
    uint64_t start;
    uint64_t end;
    micros_endpoint_t endpoint;
    uint16_t vnode;
    uint16_t descriptor;
    uint16_t previous;
    uint16_t next;
    uint16_t open_file; /* One-based open_file slot when is_ofd != 0; 0 otherwise. */
    uint8_t lock_type;
    uint8_t is_ofd;
    uint8_t reserved[8];
};

struct micros_vfs_poll_waiter {
    uint64_t reply_token;
    micros_endpoint_t endpoint;
    uint32_t want_in;
    uint32_t want_out;
    uint32_t check_valid;
    uint8_t reserved1[24];
};

enum micros_vfs_socket_state {
    MICROS_VFS_SOCK_FREE = 0,
    MICROS_VFS_SOCK_UNBOUND,
    MICROS_VFS_SOCK_BOUND,
    MICROS_VFS_SOCK_LISTENING,
    MICROS_VFS_SOCK_CONNECTING,
    MICROS_VFS_SOCK_CONNECTED,
    MICROS_VFS_SOCK_CLOSED_PEER,
};

enum micros_vfs_socket_waiter_op {
    MICROS_VFS_SOCK_WAIT_NONE = 0,
    MICROS_VFS_SOCK_WAIT_ACCEPT = 1,
    MICROS_VFS_SOCK_WAIT_RECV = 2,
    MICROS_VFS_SOCK_WAIT_SEND = 3,
    MICROS_VFS_SOCK_WAIT_CONNECT = 4,
};

struct micros_vfs_socket_dgram {
    uint16_t length;
    uint8_t rights_count;
    uint8_t family;
    uint16_t port;
    uint16_t path_len;
    uint32_t ipv4;
    uint8_t path[MICROS_VFS_SOCKET_UNIX_PATH_MAX];
};

struct micros_vfs_socket {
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
    uint16_t accept_queue[MICROS_VFS_SOCKET_BACKLOG_MAX];
    uint64_t bound_node;
    uint32_t local_ipv4;
    uint16_t local_port;
    uint16_t peer_port;
    uint32_t peer_ipv4;
    uint16_t local_path_len;
    uint16_t peer_path_len;
    uint8_t local_path[MICROS_VFS_SOCKET_UNIX_PATH_MAX];
    uint8_t peer_path[MICROS_VFS_SOCKET_UNIX_PATH_MAX];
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
    uint16_t rights_files[MICROS_VFS_SOCKET_RIGHTS_MAX];
    uint16_t rx_waiter_first;
    uint16_t rx_waiter_last;
    uint16_t tx_waiter_first;
    uint16_t tx_waiter_last;
    struct micros_vfs_socket_dgram dgrams[MICROS_VFS_SOCKET_DGRAM_MAX];
    uint8_t rx_buf[MICROS_VFS_SOCKET_BUF_SIZE];
};

struct micros_vfs_socket_waiter {
    uint64_t reply_token;
    uint64_t grant_offset;
    micros_endpoint_t endpoint;
    micros_grant_t grant;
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

union micros_vfs_waiter {
    struct micros_vfs_pipe_waiter pipe;
    struct micros_vfs_pty_waiter pty;
    struct micros_vfs_bg_job bg_job;
    struct micros_vfs_lock_waiter flock;
    struct micros_vfs_poll_waiter poll;
    struct micros_vfs_socket_waiter socket;
};

_Static_assert(sizeof(struct micros_vfs_bg_job) == 32, "bg_job stays bounded");
_Static_assert(sizeof(struct micros_vfs_lock_waiter) == 48, "lock_waiter stays bounded");
_Static_assert(sizeof(struct micros_vfs_poll_waiter) == 48, "poll_waiter stays bounded");
_Static_assert(sizeof(struct micros_vfs_socket_waiter) == 48, "socket_waiter stays bounded");
_Static_assert(sizeof(union micros_vfs_waiter) == 48, "unified waiter stays bounded");

#define MICROS_VFS_SHUTDOWN_QUIESCING UINT8_C(0x01)
#define MICROS_VFS_SHUTDOWN_UNMOUNTED UINT8_C(0x02)
#define MICROS_VFS_SHUTDOWN_DEFINED_MASK \
    (MICROS_VFS_SHUTDOWN_QUIESCING | MICROS_VFS_SHUTDOWN_UNMOUNTED)

struct micros_vfs_loop_dev {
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
    char backing_path[MICROS_VFS_BLK_PATH_MAX];
};

struct micros_vfs_crypt_dev {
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
    uint8_t uuid[MICROS_BLK_CRYPT_UUID_BYTES];
    uint8_t master_key[MICROS_BLK_CRYPT_KEY_BYTES];
    char name[MICROS_VFS_BLK_NAME_MAX];
    char backing_path[MICROS_VFS_BLK_PATH_MAX];
};

struct micros_vfs_mfs_blk_vol {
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

struct micros_vfs_vdisk_dev {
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

struct micros_vfs_part_dev {
    uint8_t in_use;
    uint8_t parent_kind; /* MICROS_VFS_BLK_DEV_VDISK or MICROS_VFS_BLK_DEV_LOOP */
    uint8_t parent_slot;
    uint8_t part_number; /* 1..MICROS_BLK_PART_MAX */
    uint8_t mbr_type;
    uint8_t scheme;      /* MICROS_BLK_PART_MBR or MICROS_BLK_PART_GPT */
    uint8_t mounted;
    uint8_t reserved0;
    uint16_t open_refs;
    uint16_t reserved1;
    uint64_t start_lba;
    uint64_t sector_count;
};

struct micros_vfs_vfat_node {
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

struct micros_vfs_vfat_vol {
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
    struct micros_fat32_bpb bpb;
    struct micros_vfs_vfat_node nodes[MICROS_VFS_VFAT_NODE_CAPACITY];
};

struct micros_vfs_ext2_vol {
    uint8_t in_use;
    uint8_t readonly;
    uint8_t mount_id;
    uint8_t dev_kind;
    uint8_t dev_slot;
    uint8_t reserved[3];
    uint32_t generation_counter;
    uint32_t reserved2;
    struct micros_ext2_super sb;
};

struct micros_vfs_9p_node {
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

struct micros_vfs_9p_vol {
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
    char tag[MICROS_P9_MOUNT_TAG_BUF];
    struct micros_vfs_9p_node nodes[MICROS_VFS_9P_NODE_CAPACITY];
};

struct micros_vfs_state {
    uint64_t initialization_magic;
    enum micros_vfs_phase phase;
    micros_endpoint_t self_endpoint;
    micros_endpoint_t vm_endpoint;
    micros_endpoint_t pm_endpoint;
    micros_endpoint_t ramfs_endpoint; /* Selected root filesystem endpoint. */
    micros_endpoint_t tty_endpoint;
    micros_endpoint_t net_endpoint; /* Optional isolated NET server endpoint (0 if absent). */
    micros_endpoint_t rs_endpoint; /* Optional RS endpoint for supervision notifications (0 if absent). */
    bool mfs_root;
    bool console_tostop;
    uint8_t poll_waiter_count;
    uint8_t dynamic_mount_count;
    uint8_t reserved;
    uint64_t next_tty_request_id;
    uint64_t last_image_token;
    uint64_t last_descriptor_token;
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
    struct micros_termios_wire console_termios;
    struct micros_winsize_wire console_winsize;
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
    enum micros_vfs_page_owner client_page_owner;
    enum micros_vfs_page_owner backend_page_owner;
    struct micros_vfs_pending_operation pending;
    struct micros_vfs_spawn_transaction spawn;
    struct micros_vfs_process_record
        processes[MICROS_VFS_PROCESS_CAPACITY];
    struct micros_vfs_rlimit_pair
        process_rlimits[MICROS_VFS_PROCESS_CAPACITY][MICROS_PM_RLIMIT_COUNT];
    struct micros_vfs_sandbox_state
        sandbox[MICROS_VFS_PROCESS_CAPACITY];
    struct micros_vfs_container_proc
        container[MICROS_VFS_PROCESS_CAPACITY];
    char uts_hostnames[MICROS_UTS_NS_CAPACITY][MICROS_UTS_HOSTNAME_MAX];
    struct micros_vfs_cgroup_view
        cgroups[MICROS_CGROUP_CAPACITY];
    struct micros_vfs_unveil_entry
        unveil_pool[MICROS_VFS_UNVEIL_ENTRY_CAPACITY];
    uint8_t path_walk_comp_buf[MICROS_VFS_SYMLINK_MAX];
    struct micros_vfs_open_file
        open_files[MICROS_VFS_OPEN_FILE_CAPACITY];
    struct micros_vfs_vnode vnodes[MICROS_VFS_VNODE_CAPACITY];
    uint16_t vnode_hash_head[MICROS_VFS_VNODE_HASH_BUCKETS]; /* 0 = empty; 1..VNODE_CAPACITY = slot+1 */
    uint16_t vnode_hash_next[MICROS_VFS_VNODE_CAPACITY]; /* 0 = end; 1..VNODE_CAPACITY = slot+1 */
    union micros_vfs_waiter
        waiters[MICROS_VFS_PROCESS_CAPACITY];
    struct micros_vfs_pipe pipes[MICROS_VFS_PIPE_CAPACITY];
    struct micros_vfs_pty ptys[MICROS_VFS_PTY_CAPACITY];
    struct micros_vfs_flock_entry locks[MICROS_VFS_LOCK_CAPACITY];
    struct micros_vfs_socket sockets[MICROS_VFS_SOCKET_CAPACITY];
    struct micros_vfs_mount mounts[MICROS_VFS_MOUNT_CAPACITY];
    struct micros_vfs_tmpfs_state tmpfs;
    struct micros_vfs_loop_dev loops[MICROS_VFS_LOOP_CAPACITY];
    struct micros_vfs_crypt_dev crypts[MICROS_VFS_CRYPT_CAPACITY];
    struct micros_vfs_vdisk_dev vdisks[MICROS_VFS_VDISK_CAPACITY];
    struct micros_vfs_part_dev parts[MICROS_VFS_PART_CAPACITY];
    struct micros_vfs_mfs_blk_vol mfs_vols[MICROS_VFS_MFS_BLK_CAPACITY];
    struct micros_vfs_9p_vol p9_vols[MICROS_VFS_9P_CAPACITY];
    struct micros_vfs_vfat_vol vfat_vols[MICROS_VFS_VFAT_CAPACITY];
    struct micros_vfs_ext2_vol ext2_vols[MICROS_VFS_EXT2_CAPACITY];
    _Alignas(4096) uint8_t client_page[MICROS_VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t backend_page[MICROS_VFS_TRANSFER_MAX];
    _Alignas(4096) uint8_t
        spawn_request_bytes[MICROS_SPAWN_REQUEST_SIZE_MAX];
    _Alignas(4096) uint8_t
        spawn_executable_bytes[
            MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
        ];
};

struct micros_vfs_request {
    uint32_t type;
    uint32_t version;
    uint32_t flags;
    micros_endpoint_t source;
    uint64_t reply_token;
    uint32_t descriptor;
    uint32_t target_descriptor;
    uint32_t command;
    uint32_t argument;
    micros_grant_t grant;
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

struct micros_vfs_result_action {
    bool active;
    uint64_t reply_token;
    uint32_t request_type;
    enum micros_vfs_result result;
    uint32_t descriptor;
    uint32_t mode;
    uint64_t transferred_count;
    uint64_t position;
    uint32_t uid;
    uint32_t gid;
};

struct micros_vfs_control_request {
    uint32_t version;
    enum micros_vfs_control_command command;
    micros_endpoint_t source;
    uint64_t reply_token;
    uint64_t lifecycle_token;
    uint64_t image_token;
    uint64_t descriptor_token;
    uint64_t semantic_pid;
    uint64_t extra;
    micros_endpoint_t parent_endpoint;
    micros_grant_t request_grant;
    uint32_t request_size;
    bool trusted_init;
    micros_endpoint_t child_endpoint;
};

struct micros_vfs_control_result_action {
    bool active;
    uint64_t reply_token;
    enum micros_vfs_control_command command;
    enum micros_vfs_control_result result;
    uint64_t image_token;
    micros_grant_t executable_grant;
    uint32_t executable_size;
    micros_grant_t request_grant;
    uint32_t request_size;
    uint64_t descriptor_token;
    uint64_t rewritten_stack;
    uint64_t signal_events;
};

struct micros_vfs_ramfs_request {
    enum micros_vfs_ramfs_operation operation;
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
    micros_grant_t grant;
    uint32_t length;
    uint32_t count;
    const uint8_t *path; /* VFS-owned lookup bytes for component lookup. */
    uint8_t *direct_buf; /* Direct VFS buffer for in-memory tmpfs I/O without kernel grants. */
    uint64_t file_size; /* Cached vnode size for MFS transfers. */
    bool lookup_final_symlink; /* Terminal existence check, without traversal. */
};

struct micros_vfs_ramfs_response {
    enum micros_ramfs_result result;
    uint64_t node;
    uint64_t file_size;
    uint64_t position;
    uint32_t count;
    uint32_t mode;
    /* MFS errors with no RAMFS equivalent use STATE plus this result. */
    enum micros_vfs_result failure;
};


struct micros_vfs_tty_request {
    enum micros_vfs_tty_operation operation;
    uint32_t flags;
    micros_grant_t grant;
    uint64_t request_id;
    uint64_t count;
    uint64_t deadline;
    uint8_t interval;
};

struct micros_vfs_tty_response {
    enum micros_tty_result result;
    uint32_t read_timing;
    uint64_t request_id;
    uint64_t transferred_count;
    uint64_t deadline;
};

typedef enum micros_vfs_client_result
(*micros_vfs_client_validate_fn)(
    void *context,
    micros_endpoint_t endpoint,
    micros_grant_t grant,
    uint64_t offset,
    size_t length,
    uint32_t permission
);

typedef enum micros_vfs_client_result
(*micros_vfs_client_copy_fn)(
    void *context,
    enum micros_vfs_client_direction direction,
    micros_endpoint_t endpoint,
    micros_grant_t grant,
    uint64_t offset,
    uint8_t *local,
    size_t length
);

typedef enum micros_vfs_backend_grant_result
(*micros_vfs_backend_grant_create_fn)(
    void *context,
    micros_endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    micros_grant_t *grant
);

typedef enum micros_vfs_backend_status
(*micros_vfs_backend_grant_revoke_fn)(
    void *context,
    micros_grant_t grant
);

typedef enum micros_vfs_backend_status
(*micros_vfs_ramfs_call_fn)(
    void *context,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
);

typedef enum micros_vfs_backend_status
(*micros_vfs_tty_call_fn)(
    void *context,
    const struct micros_vfs_tty_request *request,
    struct micros_vfs_tty_response *response
);

struct micros_vfs_control_plane_status {
    bool ds_online;
    bool sched_online;
    bool rs_online;
    micros_endpoint_t sched_endpoint;
    micros_endpoint_t rs_endpoint;
    uint64_t sched_load_samples;
    uint64_t sched_load_runnable;
    uint32_t rs_managed_count;
    uint32_t rs_service_count;
    const struct micros_rs_service_info *rs_services;
};

struct micros_vfs_io {
    micros_vfs_client_validate_fn client_validate;
    micros_vfs_client_copy_fn client_copy;
    micros_vfs_backend_grant_create_fn backend_grant_create;
    micros_vfs_backend_grant_revoke_fn backend_grant_revoke;
    micros_vfs_ramfs_call_fn ramfs_call;
    micros_vfs_tty_call_fn tty_call;
    bool (*file_exit)(void *context, micros_endpoint_t application);
    bool (*file_pending)(void *context, micros_endpoint_t application);
    bool (*notify_pm)(void *context, uint64_t events);
    enum micros_vfs_backend_status (*reply_application)(
        void *context, const struct micros_vfs_result_action *result
    );
    bool (*vm_authorize_shared)(
        void *context, micros_endpoint_t caller, uint64_t backing_key, uint32_t max_prot
    );
    bool (*vm_populate_shared)(
        void *context, micros_endpoint_t caller, uint64_t virtual_address,
        micros_grant_t grant, uint32_t flags, uint64_t backing_key,
        uint64_t file_page_index, int32_t *vm_result
    );
    bool (*net_call)(void *context, struct micros_ipc_message *message);
    micros_endpoint_t (*net_refresh_endpoint)(void *context, bool force_refresh);
    bool (*query_control_plane)(
        void *context, struct micros_vfs_control_plane_status *out
    );
    bool (*query_net_info)(
        void *context, struct micros_net_info_snapshot *out
    );
    bool (*query_net_routes)(
        void *context, struct micros_net_route_snapshot *out
    );
    bool (*query_net_fw)(
        void *context, struct micros_net_fw_snapshot *out
    );
    bool (*query_net_conntrack)(
        void *context, struct micros_net_conntrack_snapshot *out
    );
    bool (*query_net_wg)(
        void *context, struct micros_net_wg_snapshot *out
    );
    bool (*query_net_info_ns)(
        void *context, uint8_t caller_ns, struct micros_net_info_snapshot *out
    );
    bool (*query_net_routes_ns)(
        void *context, uint8_t caller_ns, struct micros_net_route_snapshot *out
    );
    bool (*query_net_routes6_ns)(
        void *context, uint8_t caller_ns, struct micros_net_route6_snapshot *out
    );
    bool (*query_net_fw_ns)(
        void *context, uint8_t caller_ns, struct micros_net_fw_snapshot *out
    );
    bool (*query_net_conntrack_ns)(
        void *context, uint8_t caller_ns, struct micros_net_conntrack_snapshot *out
    );
    bool (*query_net_netns)(
        void *context, uint8_t caller_ns, struct micros_net_netns_snapshot *out
    );
    bool (*query_net_nat)(
        void *context, uint8_t caller_ns, struct micros_net_nat_snapshot *out
    );
    bool (*query_net_bridge)(
        void *context, uint8_t caller_ns, struct micros_net_bridge_snapshot *out
    );
    enum micros_vfs_result (*net_config)(
        void *context, const struct micros_net_config_req *req, uint32_t *val_out
    );
    bool (*query_perf_snapshot)(
        void *context, struct micros_perf_snapshot *out
    );
    bool (*query_lockstat)(
        void *context, struct micros_lockstat_snapshot *out
    );
    enum micros_vfs_result (*perf_control)(
        void *context, const struct micros_perf_control_req *req
    );
    bool (*drain_perf_samples)(
        void *context, uint32_t max_samples, struct micros_perf_sample_batch *out
    );
    bool (*query_vm_stats)(
        void *context, struct micros_vm_stats_snapshot *out
    );
    bool (*query_vm_maps)(
        void *context, micros_endpoint_t target, struct micros_vm_maps_snapshot *out
    );
    enum micros_vfs_result (*vm_aslr_ctl)(
        void *context, uint32_t op, uint32_t mode, uint32_t *mode_out
    );
    enum micros_vfs_result (*vm_swap_ctl)(
        void *context, uint32_t op, const struct micros_vm_swap_chunk_desc *chunk,
        uint32_t arg, uint32_t *val_out
    );
    bool (*query_platform_info)(
        void *context, struct micros_platform_snapshot *out
    );
    bool (*read_hw_entropy)(
        void *context, uint8_t *buf, size_t len
    );
    bool (*p9_info)(
        void *context, uint32_t device_index, struct micros_p9_device_info *out
    );
    bool (*p9_transact)(
        void *context, uint32_t device_index,
        const uint8_t *tx, uint32_t tx_len,
        uint8_t *rx, uint32_t rx_cap, uint32_t *rx_len_out
    );
    bool (*blk_info)(
        void *context, uint32_t device_index, struct micros_platform_blk_info *out
    );
    bool (*blk_transfer)(
        void *context, uint32_t device_index, uint32_t direction,
        uint64_t lba, uint32_t sector_count, uint8_t *buf
    );
    bool (*blk_flush)(
        void *context, uint32_t device_index
    );
    bool (*rng_driver_op)(
        void *context, uint32_t op, micros_endpoint_t caller_ep,
        uint8_t *buf, size_t len, uint32_t *need_out
    );
    bool (*tty_refresh_endpoint)(
        void *context, micros_endpoint_t observed_source
    );
    enum micros_vfs_result (*service_ctl)(
        void *context, uint32_t target
    );
    void *context;
};

enum micros_vfs_core_error micros_vfs_state_initialize(
    struct micros_vfs_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t vm_endpoint,
    micros_endpoint_t pm_endpoint,
    micros_endpoint_t ramfs_endpoint,
    micros_endpoint_t tty_endpoint
);

/* Application calls handled by the portable core. */
bool micros_vfs_application_type_is_known(uint32_t type);

enum micros_vfs_core_error micros_vfs_state_validate(
    const struct micros_vfs_state *state
);

enum micros_vfs_core_error micros_vfs_mount(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error micros_vfs_attach_console(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint16_t root_vnode,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error micros_vfs_share_descriptor(
    struct micros_vfs_state *state,
    micros_endpoint_t source_endpoint,
    uint32_t source_descriptor,
    micros_endpoint_t destination_endpoint,
    uint32_t destination_descriptor,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error micros_vfs_detach(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    const struct micros_vfs_io *io,
    enum micros_vfs_trusted_result *result
);

enum micros_vfs_core_error micros_vfs_handle_request(
    struct micros_vfs_state *state,
    const struct micros_vfs_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error micros_vfs_handle_control(
    struct micros_vfs_state *state,
    const struct micros_vfs_control_request *request,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *action
);

enum micros_vfs_core_error micros_vfs_handle_tty_notification(
    struct micros_vfs_state *state,
    uint64_t events,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);

enum micros_vfs_core_error micros_vfs_handle_net_notification(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error micros_vfs_reset_net_sockets(
    struct micros_vfs_state *state,
    const struct micros_vfs_io *io
);

enum micros_vfs_core_error micros_vfs_handle_net_endpoint_rotated(
    struct micros_vfs_state *state,
    micros_endpoint_t new_endpoint,
    const struct micros_vfs_io *io
);

#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
enum micros_vfs_core_error micros_vfs_begin_test_drain(
    struct micros_vfs_state *state,
    micros_endpoint_t endpoint,
    uint64_t reply_token,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
);
#endif

#endif
