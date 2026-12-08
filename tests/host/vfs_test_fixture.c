#include "tests/host/vfs_test_fixture.h"
#include "tests/host/vfs_test_fixture_internal.h"

#include <string.h>

static enum micros_vfs_backend_status fixture_reply_application(
    void *context,
    const struct micros_vfs_result_action *result
)
{
    struct vfs_test_fixture *fixture = context;

    if (
        fixture == NULL
        || result == NULL
        || !result->active
        || result->reply_token == 0
        || fixture->async_reply_count
            >= sizeof(fixture->async_replies) / sizeof(fixture->async_replies[0])
    ) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    fixture->async_replies[fixture->async_reply_count++] = *result;
    return MICROS_VFS_BACKEND_OK;
}

static bool fixture_vm_authorize_shared(
    void *context,
    micros_endpoint_t caller,
    uint64_t backing_key,
    uint32_t max_prot
)
{
    struct vfs_test_fixture *fixture = context;

    if (fixture == NULL || fixture->fail_vm_authorize) {
        return false;
    }
    ++fixture->vm_authorize_calls;
    fixture->last_vm_auth_caller = caller;
    fixture->last_vm_auth_key = backing_key;
    fixture->last_vm_auth_max_prot = max_prot;
    return true;
}

static bool fixture_vm_populate_shared(
    void *context,
    micros_endpoint_t caller,
    uint64_t virtual_address,
    micros_grant_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    int32_t *vm_result
)
{
    struct vfs_test_fixture *fixture = context;

    (void)caller;
    (void)flags;
    if (fixture == NULL || grant < UINT32_C(0x100)
        || (size_t)(grant - UINT32_C(0x100)) >= MICROS_GRANT_CAPACITY) {
        return false;
    }
    size_t slot = (size_t)(grant - UINT32_C(0x100));
    if (!fixture->backend_grants[slot].active
        || fixture->backend_grants[slot].endpoint != fixture->vm_endpoint
        || fixture->backend_grants[slot].length != MICROS_VFS_TRANSFER_MAX) {
        return false;
    }
    ++fixture->vm_populate_calls;
    fixture->last_vm_pop_va = virtual_address;
    fixture->last_vm_pop_key = backing_key;
    fixture->last_vm_pop_page_idx = file_page_index;
    memcpy(fixture->last_vm_pop_bytes, fixture->backend_grants[slot].local, 16);
    *vm_result = 0;
    return true;
}

void vfs_test_fixture_initialize(
    struct vfs_test_fixture *fixture,
    micros_endpoint_t vfs_endpoint,
    micros_endpoint_t vm_endpoint,
    micros_endpoint_t pm_endpoint,
    micros_endpoint_t ramfs_endpoint,
    micros_endpoint_t tty_endpoint
)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->vfs_endpoint = vfs_endpoint;
    fixture->vm_endpoint = vm_endpoint;
    fixture->pm_endpoint = pm_endpoint;
    fixture->ramfs_endpoint = ramfs_endpoint;
    fixture->tty_endpoint = tty_endpoint;
    fixture->io.client_validate =
        vfs_test_fixture_client_validate;
    fixture->io.client_copy = vfs_test_fixture_client_copy;
    fixture->io.backend_grant_create =
        vfs_test_fixture_backend_grant_create;
    fixture->io.backend_grant_revoke =
        vfs_test_fixture_backend_grant_revoke;
    fixture->io.ramfs_call = vfs_test_fixture_ramfs_call;
    fixture->io.tty_call = vfs_test_fixture_tty_call;
    fixture->io.reply_application = fixture_reply_application;
    fixture->io.vm_authorize_shared = fixture_vm_authorize_shared;
    fixture->io.vm_populate_shared = fixture_vm_populate_shared;
    fixture->io.context = fixture;
    vfs_test_fixture_seed_ramfs(fixture);
}
