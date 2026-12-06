#include "tests/host/mfs_test.h"

#include <stdlib.h>
#include <string.h>

static bool copy_grant(
    const struct mfs_test_disk *disk, micros_endpoint_t source, micros_grant_t grant,
    uint32_t permission, size_t length
)
{
    return source == MFS_TEST_CLIENT && grant < MFS_TEST_GRANTS
        && disk->grants[grant].bytes != NULL && disk->grants[grant].permission == permission
        && length <= disk->grants[grant].length;
}

static bool copy_from(
    void *context, micros_endpoint_t source, micros_grant_t grant, uint8_t *bytes, size_t length
)
{
    const struct mfs_test_disk *disk = context;

    if (!copy_grant(disk, source, grant, MICROS_GRANT_PERMISSION_READ, length)) {
        return false;
    }
    memcpy(bytes, disk->grants[grant].bytes, length);
    return true;
}

static bool copy_to(
    void *context, micros_endpoint_t source, micros_grant_t grant,
    const uint8_t *bytes, size_t length
)
{
    const struct mfs_test_disk *disk = context;

    if (!copy_grant(disk, source, grant, MICROS_GRANT_PERMISSION_WRITE, length)) {
        return false;
    }
    memcpy(disk->grants[grant].bytes, bytes, length);
    return true;
}

static bool read_block(void *context, uint32_t block, uint8_t *bytes)
{
    const struct mfs_test_disk *disk = context;

    if (block >= MFS_TEST_BLOCKS || disk->cut || block == disk->read_error_block) {
        return false;
    }
    memcpy(bytes, disk->live[block], MICROS_MFS_BLOCK_SIZE);
    return true;
}

static bool disk_step(struct mfs_test_disk *disk)
{
    if (disk->cut || disk->writes_until_cut == 0) {
        disk->cut = true;
        return false;
    }
    if (disk->writes_until_cut != SIZE_MAX) {
        --disk->writes_until_cut;
    }
    return true;
}

static bool write_block(void *context, uint32_t block, const uint8_t *bytes, bool fua)
{
    struct mfs_test_disk *disk = context;

    if (block >= MFS_TEST_BLOCKS || !disk_step(disk)) {
        return false;
    }
    memcpy(disk->live[block], bytes, MICROS_MFS_BLOCK_SIZE);
    if (fua) {
        if (block == disk->failed_fua_block) {
            if (disk->fua_writes_to_skip == 0) {
                disk->failed_fua_block = SIZE_MAX;
                return false;
            }
            --disk->fua_writes_to_skip;
        }
        memcpy(disk->stable, disk->live, sizeof(disk->stable));
    } else if (disk->write_through) {
        memcpy(disk->stable[block], bytes, MICROS_MFS_BLOCK_SIZE);
    }
    return true;
}

static bool flush(void *context)
{
    struct mfs_test_disk *disk = context;

    if (!disk_step(disk)) {
        return false;
    }
    memcpy(disk->stable, disk->live, sizeof(disk->stable));
    return true;
}

struct micros_mfs_backend mfs_test_backend(struct mfs_test_disk *disk)
{
    disk->writes_until_cut = SIZE_MAX;
    disk->read_error_block = SIZE_MAX;
    disk->failed_fua_block = SIZE_MAX;
    return (struct micros_mfs_backend){disk, copy_from, copy_to, read_block, write_block, flush};
}

void mfs_test_reboot(struct mfs_test_disk *disk)
{
    memcpy(disk->live, disk->stable, sizeof(disk->live));
    disk->cut = false;
    disk->writes_until_cut = SIZE_MAX;
}

void mfs_test_put32(uint8_t *bytes, uint32_t value)
{
    memcpy(bytes, &value, sizeof(value));
}

void mfs_test_put64(uint8_t *bytes, uint64_t value)
{
    memcpy(bytes, &value, sizeof(value));
}

uint32_t mfs_test_get32(const uint8_t *bytes)
{
    uint32_t value;

    memcpy(&value, bytes, sizeof(value));
    return value;
}

uint64_t mfs_test_get64(const uint8_t *bytes)
{
    uint64_t value;

    memcpy(&value, bytes, sizeof(value));
    return value;
}

struct micros_ipc_message mfs_test_request(uint32_t type, struct mfs_test_node node)
{
    struct micros_ipc_message request = {.source = MFS_TEST_CLIENT, .type = type};

    mfs_test_put32(request.payload, MICROS_MFS_PROTOCOL_VERSION);
    mfs_test_put32(&request.payload[8], node.ino);
    mfs_test_put32(&request.payload[12], node.generation);
    return request;
}

enum micros_mfs_result mfs_test_call(
    struct micros_mfs_state *state, const struct micros_mfs_backend *backend,
    const struct micros_ipc_message *request, struct micros_ipc_message *reply
)
{
    micros_mfs_handle_request(state, backend, request, reply);
    if (reply->type != MICROS_MFS_MESSAGE_RESULT
        || mfs_test_get32(reply->payload) != MICROS_MFS_PROTOCOL_VERSION
        || mfs_test_get32(&reply->payload[4]) != request->type) {
        abort();
    }
    return (enum micros_mfs_result)(int32_t)mfs_test_get32(&reply->payload[8]);
}

struct mfs_test_node mfs_test_reply_node(const struct micros_ipc_message *reply)
{
    return (struct mfs_test_node){
        mfs_test_get32(&reply->payload[12]), mfs_test_get32(&reply->payload[16]),
    };
}
