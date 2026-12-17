#ifndef MICROS_TESTS_HOST_MFS_TEST_H
#define MICROS_TESTS_HOST_MFS_TEST_H

#include "servers/mfs/mfs_core.h"

enum { MFS_TEST_BLOCKS = 160, MFS_TEST_GRANTS = 4 };

#define MFS_TEST_CLIENT UINT32_C(0x1004)

struct mfs_test_grant {
    void *bytes;
    size_t length;
    uint32_t permission;
};

struct mfs_test_disk {
    uint8_t live[MFS_TEST_BLOCKS][MICROS_MFS_BLOCK_SIZE];
    uint8_t stable[MFS_TEST_BLOCKS][MICROS_MFS_BLOCK_SIZE];
    struct mfs_test_grant grants[MFS_TEST_GRANTS];
    size_t writes_until_cut;
    size_t read_error_block;
    size_t failed_fua_block;
    size_t fua_writes_to_skip;
    bool cut;
    bool write_through;
};

struct mfs_test_node {
    uint32_t ino;
    uint32_t generation;
};

struct micros_mfs_backend mfs_test_backend(struct mfs_test_disk *disk);
void mfs_test_reboot(struct mfs_test_disk *disk);
struct micros_ipc_message mfs_test_request(uint32_t type, struct mfs_test_node node);
void mfs_test_put32(uint8_t *bytes, uint32_t value);
void mfs_test_put64(uint8_t *bytes, uint64_t value);
uint32_t mfs_test_get32(const uint8_t *bytes);
uint64_t mfs_test_get64(const uint8_t *bytes);
enum micros_mfs_result mfs_test_call(
    struct micros_mfs_state *state,
    const struct micros_mfs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
);
struct mfs_test_node mfs_test_reply_node(const struct micros_ipc_message *reply);

#endif
