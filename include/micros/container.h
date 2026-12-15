#ifndef MICROS_CONTAINER_H
#define MICROS_CONTAINER_H

#include <stdint.h>

/* Namespace capacities (slot 0 is always the permanent host root namespace). */
enum {
    MICROS_UTS_NS_CAPACITY = 8,
    MICROS_PID_NS_CAPACITY = 8,
    MICROS_MNT_NS_CAPACITY = 8,
    MICROS_NET_NS_CAPACITY = 4,
    MICROS_CGROUP_CAPACITY = 8,
    MICROS_CGROUP_NAME_MAX = 32,
    MICROS_UTS_HOSTNAME_MAX = 64,
    MICROS_CGROUP_CPU_WEIGHT_MIN = 1,
    MICROS_CGROUP_CPU_WEIGHT_DEFAULT = 100,
    MICROS_CGROUP_CPU_WEIGHT_MAX = 10000,
};

/* Linux-compatible namespace clone/unshare flags. */
#define MICROS_CLONE_NEWNS  UINT32_C(0x00020000)
#define MICROS_CLONE_NEWUTS UINT32_C(0x04000000)
#define MICROS_CLONE_NEWPID UINT32_C(0x20000000)
#define MICROS_CLONE_NEWNET UINT32_C(0x40000000)
#define MICROS_CLONE_DEFINED_MASK \
    (MICROS_CLONE_NEWNS | MICROS_CLONE_NEWUTS | MICROS_CLONE_NEWPID | MICROS_CLONE_NEWNET)

/* Sub-operations for MICROS_PM_MESSAGE_CONTAINER (0x00010026). */
#define MICROS_PM_CONTAINER_UNSHARE          UINT32_C(1)
#define MICROS_PM_CONTAINER_SETNS            UINT32_C(2)
#define MICROS_PM_CONTAINER_GET_INFO         UINT32_C(3)
#define MICROS_PM_CONTAINER_SETHOSTNAME      UINT32_C(4)
#define MICROS_PM_CONTAINER_CGROUP_CREATE    UINT32_C(5)
#define MICROS_PM_CONTAINER_CGROUP_DELETE    UINT32_C(6)
#define MICROS_PM_CONTAINER_CGROUP_SET_LIMIT UINT32_C(7)
#define MICROS_PM_CONTAINER_CGROUP_ATTACH    UINT32_C(8)
#define MICROS_PM_CONTAINER_CGROUP_QUERY     UINT32_C(9)

/* Cgroup limit kinds for MICROS_PM_CONTAINER_CGROUP_SET_LIMIT. */
#define MICROS_CGROUP_LIMIT_PIDS_MAX   UINT32_C(1)
#define MICROS_CGROUP_LIMIT_MEMORY_MAX UINT32_C(2)
#define MICROS_CGROUP_LIMIT_CPU_WEIGHT UINT32_C(3)

/* Sub-operations for MICROS_VFS_CONTROL_SYNC_CONTAINER (21). */
#define MICROS_VFS_CONTAINER_UNSHARE_MNT   UINT64_C(1)
#define MICROS_VFS_CONTAINER_SET_MNT_NS    UINT64_C(2)
#define MICROS_VFS_CONTAINER_SYNC_PROC     UINT64_C(3)
#define MICROS_VFS_CONTAINER_SYNC_HOST_LO  UINT64_C(4)
#define MICROS_VFS_CONTAINER_SYNC_HOST_HI  UINT64_C(5)
#define MICROS_VFS_CONTAINER_SYNC_CGROUP   UINT64_C(6)
#define MICROS_VFS_CONTAINER_UNSHARE_NET   UINT64_C(7)
#define MICROS_VFS_CONTAINER_SET_NET_NS    UINT64_C(8)

/* Sub-operations for MICROS_VM_CONTROL_SYNC_CGROUP (11). */
#define MICROS_VM_CGROUP_SET_LIMIT UINT64_C(1)
#define MICROS_VM_CGROUP_ATTACH    UINT64_C(2)
#define MICROS_VM_CGROUP_QUERY     UINT64_C(3)
#define MICROS_VM_CGROUP_RESET     UINT64_C(4)

struct micros_cgroup_limit_wire {
    char name[MICROS_CGROUP_NAME_MAX];
    uint32_t limit_kind;
    uint32_t reserved;
    uint64_t value;
};

_Static_assert(
    sizeof(struct micros_cgroup_limit_wire) == 48,
    "cgroup limit wire ABI must remain 48 bytes"
);

struct micros_cgroup_stat_entry {
    uint8_t in_use;
    uint8_t id;
    uint16_t reserved0;
    uint32_t pids_current;
    uint32_t pids_max;
    uint32_t pids_events;
    uint32_t cpu_weight;
    uint32_t oom_kills;
    uint64_t memory_current_bytes;
    uint64_t memory_max_bytes;
    uint64_t cpu_usage_ns;
    char name[MICROS_CGROUP_NAME_MAX];
};

_Static_assert(
    sizeof(struct micros_cgroup_stat_entry) == 80,
    "cgroup stat entry ABI must remain 80 bytes"
);

struct micros_cgroup_snapshot {
    uint32_t count;
    uint32_t reserved;
    struct micros_cgroup_stat_entry entries[MICROS_CGROUP_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_cgroup_snapshot) == 648,
    "cgroup snapshot ABI must remain 648 bytes"
);

#endif
