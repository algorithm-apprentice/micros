#ifndef _MICROS_POSIX_SYS_CGROUP_H
#define _MICROS_POSIX_SYS_CGROUP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define CGROUP_LIMIT_PIDS_MAX   1
#define CGROUP_LIMIT_MEMORY_MAX 2
#define CGROUP_LIMIT_CPU_WEIGHT 3

#define CGROUP_NAME_MAX  32
#define CGROUP_MAX_COUNT 8

struct cgroup_stat {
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
    char name[CGROUP_NAME_MAX];
};

int cgroup_create(const char *name);
int cgroup_delete(const char *name);
int cgroup_set_limit(const char *name, int limit_kind, uint64_t value);
int cgroup_attach(const char *name, pid_t pid);
int cgroup_stat(struct cgroup_stat *entries, size_t max_entries);

#endif
