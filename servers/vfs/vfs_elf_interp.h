#ifndef MICROS_SERVERS_VFS_ELF_INTERP_H
#define MICROS_SERVERS_VFS_ELF_INTERP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/spawn/spawn_request.h"
#include "micros/vfs.h"

enum {
    MICROS_VFS_ELF_INTERP_PATH_MAX = 128,
};

enum vfs_elf_interp_status {
    VFS_ELF_INTERP_NONE = 0,
    VFS_ELF_INTERP_OK = 1,
    VFS_ELF_INTERP_INVALID = 2,
};

enum vfs_elf_interp_status vfs_elf_parse_interp(
    const uint8_t *bytes,
    size_t size,
    char *interp_out,
    size_t interp_cap
);

enum micros_vfs_control_result vfs_elf_rewrite_interp_request(
    const uint8_t *orig_request_bytes,
    const struct micros_spawn_request *orig_decoded,
    const char *interp_path,
    bool by_fd,
    uint32_t exec_fd,
    bool secure_mode,
    uint8_t *out_bytes,
    size_t out_cap,
    uint32_t *out_size,
    uint64_t *expected_stack_out
);

#endif
