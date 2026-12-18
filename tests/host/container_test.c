#include "micros/container.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"
#include "servers/pm/pm_coordinator.h"
#include "servers/pm/pm_coordinator_internal.h"
#include "servers/pm/pm_internal.h"
#include "servers/vfs/vfs_internal.h"
#include "servers/vm/vm_dynamic.h"
#include "tests/host/vfs_core_test_fixture.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t pack8(const char *s)
{
    uint64_t v = 0U;

    for (size_t i = 0U; i < 8U; ++i) {
        v |= ((uint64_t)(uint8_t)s[i]) << (i * 8U);
    }
    return v;
}

/* ---------- 1. VM Cgroup Memory Accounting & OOM Enforcement ---------- */

static uint64_t g_vm_next_pa = UINT64_C(0x90000000);

static bool vm_mock_resolve(void *ctx, micros_endpoint_t ep, uint16_t *slot_out)
{
    (void)ctx;
    *slot_out = (uint16_t)(ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U));
    return true;
}

static bool vm_mock_alloc(void *ctx, uint64_t *pa_out)
{
    (void)ctx;
    *pa_out = g_vm_next_pa;
    g_vm_next_pa += 4096U;
    return true;
}

static void vm_mock_free(void *ctx, uint64_t pa)
{
    (void)ctx;
    (void)pa;
}

static enum micros_syscall_abi_result vm_mock_ok_tbl(
    void *c, micros_endpoint_t e, uint32_t m, uint64_t p
)
{
    (void)c; (void)e; (void)m; (void)p;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_map(
    void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t pr, uint32_t fl
)
{
    (void)c; (void)e; (void)v; (void)p; (void)pr; (void)fl;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_prot(
    void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t pr
)
{
    (void)c; (void)e; (void)v; (void)p; (void)pr;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_unmap(
    void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t fl
)
{
    (void)c; (void)e; (void)v; (void)p; (void)fl;
    return MICROS_SYSCALL_ABI_OK;
}

static uint32_t g_vm_resume_count;
static uint32_t g_vm_kill_count;
static uint32_t g_vm_last_kill_cause;

static enum micros_syscall_abi_result vm_mock_resume(
    void *c, micros_endpoint_t e, uint64_t t
)
{
    (void)c; (void)e; (void)t;
    ++g_vm_resume_count;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_kill(
    void *c, micros_endpoint_t e, uint64_t t, uint32_t cause
)
{
    (void)c; (void)e; (void)t;
    ++g_vm_kill_count;
    g_vm_last_kill_cause = cause;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_exit_unmap(
    void *c, uint64_t et, uint64_t lt, uint64_t mg, uint64_t va, uint64_t pa, uint32_t fl
)
{
    (void)c; (void)et; (void)lt; (void)mg; (void)va; (void)pa; (void)fl;
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_exit_rmtbl(
    void *c, uint64_t et, uint64_t lt, uint64_t mg, uint32_t mi, uint64_t pa
)
{
    (void)c; (void)et; (void)lt; (void)mg; (void)mi; (void)pa;
    return MICROS_SYSCALL_ABI_OK;
}

static bool test_vm_cgroup_memory_and_oom(void)
{
    static struct micros_vm_region_store store;
    const struct micros_vm_dynamic_backend be = {
        .resolve_application = vm_mock_resolve,
        .alloc_frame = vm_mock_alloc,
        .free_frame = vm_mock_free,
        .install_table = vm_mock_ok_tbl,
        .remove_table = vm_mock_ok_tbl,
        .map_page = vm_mock_ok_map,
        .protect_page = vm_mock_ok_prot,
        .unmap_page = vm_mock_ok_unmap,
        .fault_resume = vm_mock_resume,
        .fault_kill = vm_mock_kill,
        .exit_unmap_page = vm_mock_exit_unmap,
        .exit_remove_table = vm_mock_exit_rmtbl,
    };
    micros_endpoint_t ep5 = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 5U);
    micros_endpoint_t ep6 = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 6U);
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply reply;
    uint64_t addr5 = 0U, addr6 = 0U;
    uint32_t used = 0U, maxp = 0U, oom_cnt = 0U;

    g_vm_resume_count = 0U;
    g_vm_kill_count = 0U;
    g_vm_last_kill_cause = 0U;
    micros_vm_region_store_init(&store);
    CHECK(micros_vm_dynamic_cgroup_set_limit(&store, 1U, 3U));
    CHECK(micros_vm_dynamic_cgroup_attach(&store, 5U, 1U));

    /* Map 5 pages in slot 5 (cgroup 1, limit 3 pages) and 2 pages in slot 6 (root cgroup 0). */
    micros_vm_user_encode_mmap(
        0U, 5U * 4096U, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = ep5;
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply) && reply.result == MICROS_VM_USER_RESULT_OK);
    addr5 = reply.address;

    micros_vm_user_encode_mmap(
        0U, 2U * 4096U, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = ep6;
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply) && reply.result == MICROS_VM_USER_RESULT_OK);
    addr6 = reply.address;

    /* Fault 3 pages in slot 5 -> succeeds cleanly! */
    for (uint32_t i = 0U; i < 3U; ++i) {
        struct micros_vm_page_fault_info fi = {
            .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
            .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
            .endpoint = ep5,
            .cause = 15U,
            .fault_token = 10U + i,
            .fault_address = addr5 + (uint64_t)i * 4096U,
        };
        CHECK(micros_vm_dynamic_handle_page_fault(&store, &be, NULL, &fi));
    }
    CHECK(g_vm_resume_count == 3U && g_vm_kill_count == 0U);
    CHECK(micros_vm_dynamic_cgroup_query(&store, 1U, &used, &maxp, &oom_cnt));
    CHECK(used == 3U && maxp == 3U && oom_cnt == 0U);
    CHECK(micros_vm_region_store_validate(&store));

    /* 4th page fault in slot 5 -> hits cgroup memory.max -> MICROS_FAULT_CAUSE_OOM! */
    {
        struct micros_vm_page_fault_info fi = {
            .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
            .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
            .endpoint = ep5,
            .cause = 15U,
            .fault_token = 20U,
            .fault_address = addr5 + 3U * 4096U,
        };
        CHECK(micros_vm_dynamic_handle_page_fault(&store, &be, NULL, &fi));
        CHECK(g_vm_kill_count == 1U && g_vm_last_kill_cause == MICROS_FAULT_CAUSE_OOM);
    }
    CHECK(micros_vm_dynamic_cgroup_query(&store, 1U, &used, &maxp, &oom_cnt));
    CHECK(used == 3U && oom_cnt == 1U);

    /* Root cgroup 0 (slot 6) is completely unaffected by cgroup 1 OOM! */
    {
        struct micros_vm_page_fault_info fi = {
            .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
            .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
            .endpoint = ep6,
            .cause = 15U,
            .fault_token = 21U,
            .fault_address = addr6,
        };
        CHECK(micros_vm_dynamic_handle_page_fault(&store, &be, NULL, &fi));
        CHECK(g_vm_resume_count == 4U && g_vm_kill_count == 1U);
    }
    CHECK(micros_vm_region_store_validate(&store));

    /* Migrate slot 5 from cgroup 1 -> cgroup 2 transfers its 3 pages cleanly! */
    CHECK(micros_vm_dynamic_cgroup_attach(&store, 5U, 2U));
    CHECK(micros_vm_dynamic_cgroup_query(&store, 1U, &used, &maxp, &oom_cnt) && used == 0U);
    CHECK(micros_vm_dynamic_cgroup_query(&store, 2U, &used, &maxp, &oom_cnt) && used == 3U);
    CHECK(micros_vm_region_store_validate(&store));

    /* Reset cgroup 1 succeeds now that it is empty; reset cgroup 2 fails while pages remain. */
    CHECK(micros_vm_dynamic_cgroup_reset(&store, 1U));
    CHECK(!micros_vm_dynamic_cgroup_reset(&store, 2U));

    /* Exit release refunds slot 5's 3 pages from cgroup 2 and resets slot 5 to cgroup 0! */
    CHECK(micros_vm_dynamic_release_process_exit(&store, &be, NULL, 5U, 1U, 1U, 1U));
    CHECK(micros_vm_dynamic_cgroup_query(&store, 2U, &used, &maxp, &oom_cnt) && used == 0U);
    CHECK(store.processes[5U].cgroup_id == 0U);
    CHECK(micros_vm_dynamic_cgroup_reset(&store, 2U));
    CHECK(micros_vm_region_store_validate(&store));
    return true;
}

/* ---------- 2. VFS Mount Namespaces & Container /proc Views ---------- */

struct vfs_ct_harness {
    struct vfs_core_test_context vfs;
    struct micros_vfs_io io;
};

static bool ct_init_vfs(struct vfs_ct_harness *h)
{
    size_t pslot = 0U;

    memset(h, 0, sizeof(*h));
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    CHECK(vfs_find_process(&h->vfs.state, h->vfs.application_endpoint, &pslot));
    h->vfs.state.processes[pslot].semantic_pid = 1U;
    h->vfs.state.container[pslot].ns_pid = 1U;
    h->io = h->vfs.fixture.io;
    return true;
}

static bool ct_add_grant(
    struct vfs_ct_harness *h, micros_endpoint_t ep, const void *buf, size_t sz,
    uint32_t perms, micros_grant_t *out
)
{
    *out = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, perms, (const uint8_t *)buf, sz
    );
    return *out != MICROS_GRANT_NONE;
}

static bool ct_vfs_path(
    struct vfs_ct_harness *h, micros_endpoint_t ep, uint32_t type,
    const char *path, uint32_t flags, uint32_t mode, struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, type);
    micros_grant_t g = MICROS_GRANT_NONE;
    size_t plen = strlen(path) + 1U;

    CHECK(ct_add_grant(h, ep, path, plen, MICROS_GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.grant = g;
    req.path_length = (uint32_t)plen;
    req.open_flags = flags;
    req.mode = mode;
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, act) == MICROS_VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return true;
}

static bool ct_vfs_close(struct vfs_ct_harness *h, micros_endpoint_t ep, uint32_t fd)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    struct micros_vfs_result_action act = {0};

    req.source = ep;
    req.descriptor = fd;
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == MICROS_VFS_CORE_OK);
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool ct_vfs_read_file(
    struct vfs_ct_harness *h, micros_endpoint_t ep, const char *path,
    char *out, size_t out_cap
)
{
    struct micros_vfs_result_action act = {0};
    micros_grant_t g = MICROS_GRANT_NONE;
    struct micros_vfs_request rreq = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_READ);

    memset(out, 0, out_cap);
    CHECK(ct_vfs_path(h, ep, MICROS_VFS_MESSAGE_OPEN, path, MICROS_VFS_OPEN_READ, 0U, &act));
    if (act.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    uint32_t fd = act.descriptor;
    CHECK(ct_add_grant(h, ep, out, out_cap - 1U, MICROS_GRANT_PERMISSION_WRITE, &g));
    rreq.source = ep;
    rreq.descriptor = fd;
    rreq.grant = g;
    rreq.count = (uint32_t)(out_cap - 1U);
    CHECK(micros_vfs_handle_request(&h->vfs.state, &rreq, &h->io, &act) == MICROS_VFS_CORE_OK);
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    {
        uint8_t *gbytes = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);

        CHECK(gbytes != NULL && act.transferred_count < out_cap);
        memcpy(out, gbytes, (size_t)act.transferred_count);
        out[act.transferred_count] = '\0';
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    CHECK(ct_vfs_close(h, ep, fd));
    return true;
}

static bool ct_vfs_mount(
    struct vfs_ct_harness *h, micros_endpoint_t ep,
    const char *fstype, const char *source, const char *target, uint32_t flags,
    enum micros_vfs_result *res_out
)
{
    struct micros_vfs_mount_wire wire;
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_MOUNT);
    struct micros_vfs_result_action act = {0};
    micros_grant_t g = MICROS_GRANT_NONE;

    memset(&wire, 0, sizeof(wire));
    wire.flags = flags;
    wire.fstype_len = (uint32_t)strlen(fstype);
    wire.source_len = (uint32_t)strlen(source);
    wire.target_len = (uint32_t)strlen(target);
    memcpy(wire.fstype, fstype, wire.fstype_len);
    memcpy(wire.source, source, wire.source_len);
    memcpy(wire.target, target, wire.target_len);
    CHECK(ct_add_grant(h, ep, &wire, sizeof(wire), MICROS_GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.grant = g;
    req.path_length = sizeof(wire);
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == MICROS_VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    *res_out = act.result;
    return true;
}

static bool test_vfs_mount_ns_and_proc(void)
{
    static struct vfs_ct_harness h;
    struct micros_vfs_result_action act = {0};
    struct micros_vfs_control_result_action cact = {0};
    enum micros_vfs_result mres = MICROS_VFS_RESULT_OK;
    char text[1024];

    CHECK(ct_init_vfs(&h));
    micros_endpoint_t ep_a = h.vfs.application_endpoint;
    micros_endpoint_t ep_b = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 9U);

    /* Create mountpoints /hm and /pm, and fork process B (pid 2) from A (pid 1). */
    CHECK(ct_vfs_path(&h, ep_a, MICROS_VFS_MESSAGE_MKDIR, "/hm", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_path(&h, ep_a, MICROS_VFS_MESSAGE_MKDIR, "/pm", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    {
        struct micros_vfs_control_request fork_req = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_FORK_PROCESS,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 10U,
            .lifecycle_token = 100U,
            .parent_endpoint = ep_a,
            .child_endpoint = ep_b,
            .semantic_pid = 2U,
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &fork_req, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    }

    /* Host A mounts tmpfs at /hm (visible in mnt_ns 0). */
    CHECK(ct_vfs_mount(&h, ep_a, "tmpfs", "hosttmp", "/hm", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_path(&h, ep_a, MICROS_VFS_MESSAGE_OPEN, "/hm/hostfile",
                      MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_close(&h, ep_a, act.descriptor));

    /* B unshares mount namespace -> gets mnt_ns = 1, inherits /hm! */
    {
        struct micros_vfs_control_request ureq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 11U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_MNT | ((uint64_t)ep_b << 32),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 1U);
    }

    /* B mounts private tmpfs at /pm and creates /pm/secret. */
    CHECK(ct_vfs_mount(&h, ep_b, "tmpfs", "privtmp", "/pm", 0U, &mres) && mres == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_path(&h, ep_b, MICROS_VFS_MESSAGE_OPEN, "/pm/secret",
                      MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_close(&h, ep_b, act.descriptor));

    /* Isolation check: B sees /pm/secret and /proc/mounts lists /pm; host A sees NEITHER! */
    CHECK(ct_vfs_path(&h, ep_b, MICROS_VFS_MESSAGE_OPEN, "/pm/secret", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_close(&h, ep_b, act.descriptor));
    CHECK(ct_vfs_path(&h, ep_a, MICROS_VFS_MESSAGE_OPEN, "/pm/secret", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/mounts", text, sizeof(text)));
    CHECK(strstr(text, "/pm tmpfs") != NULL && strstr(text, "/hm tmpfs") != NULL);
    CHECK(ct_vfs_read_file(&h, ep_a, "/proc/mounts", text, sizeof(text)));
    CHECK(strstr(text, "/pm tmpfs") == NULL && strstr(text, "/hm tmpfs") != NULL);

    /* Security check: B cannot remount shared host mount /hm or /! */
    CHECK(ct_vfs_mount(&h, ep_b, "tmpfs", "hosttmp", "/hm",
                       MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, &mres)
          && mres == MICROS_VFS_RESULT_PERM);

    /* B unmounts /hm: detached from mnt_ns 1 only; host A still sees /hm/hostfile! */
    CHECK(ct_vfs_path(&h, ep_b, MICROS_VFS_MESSAGE_UMOUNT, "/hm", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_path(&h, ep_b, MICROS_VFS_MESSAGE_OPEN, "/hm/hostfile", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(ct_vfs_path(&h, ep_a, MICROS_VFS_MESSAGE_OPEN, "/hm/hostfile", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ct_vfs_close(&h, ep_a, act.descriptor));

    /* Sync UTS hostname "box1", cgroup 1 "web", and B's container metadata -> verify /proc views! */
    {
        char hlo[32] = "box1";
        char cgname[24] = "web";
        struct micros_vfs_control_request hreq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 12U,
            .lifecycle_token = MICROS_VFS_CONTAINER_SYNC_HOST_LO | (UINT64_C(1) << 32),
            .semantic_pid = pack8(hlo),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &hreq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

        struct micros_vfs_control_request cgreq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 13U,
            .lifecycle_token = MICROS_VFS_CONTAINER_SYNC_CGROUP
                | ((UINT64_C(1) | (UINT64_C(1) << 8) | (UINT64_C(1) << 16)) << 32),
            .semantic_pid = UINT64_C(4) | (UINT64_C(200) << 16) | (UINT64_C(64) << 32),
            .image_token = pack8(cgname),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &cgreq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

        struct micros_vfs_control_request preq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 14U,
            .lifecycle_token = MICROS_VFS_CONTAINER_SYNC_PROC | ((uint64_t)ep_b << 32),
            .semantic_pid = 1U, /* ns_pid = 1 */
            .image_token = UINT64_C(1) | (UINT64_C(1) << 8) | (UINT64_C(1) << 16),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &preq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    }

    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/sys/kernel/hostname", text, sizeof(text)));
    CHECK(strcmp(text, "box1\n") == 0);
    CHECK(ct_vfs_read_file(&h, ep_a, "/proc/sys/kernel/hostname", text, sizeof(text)));
    CHECK(strcmp(text, "micros\n") == 0);

    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/self/ns", text, sizeof(text)));
    CHECK(strcmp(text, "uts:[1]\npid:[1]\nmnt:[1]\nnet:[0]\n") == 0);

    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/self/cgroup", text, sizeof(text)));
    CHECK(strcmp(text, "0::/web\n") == 0);

    /* Validate VFS state WHILE all 4 new /proc virtual files are simultaneously open! */
    {
        static const char *const vpaths[4] = {
            "/proc/sys/kernel/hostname",
            "/proc/cgroups",
            "/proc/self/ns",
            "/proc/self/cgroup",
        };
        uint32_t open_fds[4] = {0};

        for (size_t i = 0U; i < 4U; ++i) {
            struct micros_vfs_result_action oact = {0};

            CHECK(ct_vfs_path(&h, ep_b, MICROS_VFS_MESSAGE_OPEN, vpaths[i], MICROS_VFS_OPEN_READ, 0U, &oact));
            CHECK(oact.result == MICROS_VFS_RESULT_OK);
            open_fds[i] = oact.descriptor;
        }
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
        for (size_t i = 0U; i < 4U; ++i) {
            struct micros_vfs_request creq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_CLOSE);
            struct micros_vfs_result_action cact_close = {0};

            creq.source = ep_b;
            creq.descriptor = open_fds[i];
            CHECK(micros_vfs_handle_request(&h.vfs.state, &creq, &h.io, &cact_close) == MICROS_VFS_CORE_OK);
            CHECK(cact_close.result == MICROS_VFS_RESULT_OK);
        }
    }

    /* Host (pid_ns 0) sees all cgroups; container (pid_ns 1) sees only its own cgroup */
    CHECK(ct_vfs_read_file(&h, ep_a, "/proc/cgroups", text, sizeof(text)));
    CHECK(strstr(text, "0\t/\t1\tmax\tmax\t100\n") != NULL);
    CHECK(strstr(text, "\tweb\t1\t4\t256\t200\n") != NULL);
    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/cgroups", text, sizeof(text)));
    CHECK(strstr(text, "\tweb\t1\t4\t256\t200\n") != NULL);
    CHECK(strstr(text, "0\t/\t") == NULL);

    /* Consistency regression: vfs_virtual_canonicalize_path in pid_ns 1 uses ns_pid (not global semantic_pid)! */
    {
        micros_endpoint_t ep_b2 = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 22U);
        enum micros_vfs_trusted_result tr = MICROS_VFS_TRUSTED_OK;

        CHECK(micros_vfs_attach_console(&h.vfs.state, ep_b2, 0U, &tr) == MICROS_VFS_CORE_OK
              && tr == MICROS_VFS_TRUSTED_OK);
        size_t slot_b = 0U, slot_b2 = 0U;
        for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (h.vfs.state.processes[i].state == MICROS_VFS_PROCESS_ACTIVE) {
                if (h.vfs.state.processes[i].endpoint == ep_b) slot_b = i;
                if (h.vfs.state.processes[i].endpoint == ep_b2) slot_b2 = i;
            }
        }
        h.vfs.state.processes[slot_b2].semantic_pid = 99U;
        struct micros_vfs_control_request sreq2 = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 69U,
            .lifecycle_token = MICROS_VFS_CONTAINER_SYNC_PROC | ((uint64_t)ep_b2 << 32),
            .semantic_pid = 2U,
            .image_token = UINT64_C(1) | (UINT64_C(1) << 8) | (UINT64_C(1) << 16),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &sreq2, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);

        char canon[64];
        size_t clen = 0U;
        bool is_proc = false;
        struct micros_vfs_request creq = {0};
        creq.source = ep_b;
        CHECK(vfs_virtual_canonicalize_path(
            &h.vfs.state, slot_b, &creq, (const uint8_t *)"/proc/2/status", 15U,
            canon, sizeof(canon), &clen, &is_proc
        ));
        CHECK(is_proc && strcmp(canon, "/proc/2/status") == 0);
        CHECK(micros_vfs_detach(&h.vfs.state, ep_b2, &h.io, &tr) == MICROS_VFS_CORE_OK
              && tr == MICROS_VFS_TRUSTED_OK);
    }

    /* Chrooted process cannot UNSHARE_MNT or SET_MNT_NS (returns ACCESS -> EPERM). */
    {
        size_t pslot_a = 0U;
        for (size_t i = 0U; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (h.vfs.state.processes[i].state == MICROS_VFS_PROCESS_ACTIVE
                && h.vfs.state.processes[i].endpoint == ep_a) {
                pslot_a = i;
                break;
            }
        }
        uint16_t saved_root_vnode = h.vfs.state.processes[pslot_a].root_vnode;
        h.vfs.state.processes[pslot_a].root_vnode = saved_root_vnode + 1U;
        struct micros_vfs_control_request ureq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 70U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_MNT | ((uint64_t)ep_a << 32),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
        ureq.lifecycle_token = MICROS_VFS_CONTAINER_SET_MNT_NS | ((uint64_t)ep_a << 32);
        ureq.semantic_pid = 0U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ureq, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_ACCESS);
        h.vfs.state.processes[pslot_a].root_vnode = saved_root_vnode;
    }

    /* 2b. Atomic UNSHARE_NET + SET_NET_NS + combined UNSHARE_MNT|NET + exit cleanup */
    {
        struct micros_vfs_control_request nreq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_CONTAINER,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 77U,
            .lifecycle_token = MICROS_VFS_CONTAINER_UNSHARE_NET | ((uint64_t)ep_b << 32),
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &nreq, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 1U);
        CHECK(ct_vfs_read_file(&h, ep_b, "/proc/self/ns", text, sizeof(text)));
        CHECK(strcmp(text, "uts:[1]\npid:[1]\nmnt:[1]\nnet:[1]\n") == 0);

        /* ep_a joins netns 1 via SET_NET_NS, then returns to 0 */
        nreq.lifecycle_token = MICROS_VFS_CONTAINER_SET_NET_NS | ((uint64_t)ep_a << 32);
        nreq.semantic_pid = 1U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &nreq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        nreq.semantic_pid = 0U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &nreq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK);
        /* Invalid/unused netns rejected with NOT_FOUND */
        nreq.semantic_pid = 2U;
        CHECK(micros_vfs_handle_control(&h.vfs.state, &nreq, &h.io, &cact) == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_NOT_FOUND);
        CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    }

    /* PID-ns filtered /proc/<pid>: B sees itself as /proc/1 and CANNOT see host pid 2! */
    CHECK(ct_vfs_read_file(&h, ep_b, "/proc/1/status", text, sizeof(text)));
    CHECK(strstr(text, "Pid:\t1\n") != NULL && strstr(text, "NSnet:\t1\n") != NULL
          && strstr(text, "Cgroup:\tweb\n") != NULL);
    CHECK(!ct_vfs_read_file(&h, ep_b, "/proc/2/status", text, sizeof(text)));

    /* Exiting B automatically releases mnt_ns 1, net_ns 1, AND destroys private tmpfs /pm! */
    {
        struct micros_vfs_control_request ereq = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_EXIT_PROCESS,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 15U,
            .lifecycle_token = 101U,
            .child_endpoint = ep_b,
            .semantic_pid = 2U,
        };
        CHECK(micros_vfs_handle_control(&h.vfs.state, &ereq, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    }
    CHECK((h.vfs.state.mnt_ns_used_mask & UINT8_C(0x02)) == 0U);
    CHECK((h.vfs.state.net_ns_used_mask & UINT8_C(0x02)) == 0U);
    CHECK(h.vfs.state.dynamic_mount_count == 1U); /* only /hm remains */
    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);
    return true;
}

/* ---------- 3. PM UTS/PID Namespaces & Cgroups Coordinator ---------- */

struct pm_grant_mock {
    uint8_t buf[1024];
    size_t len;
};

static struct pm_grant_mock g_pm_grant;

static micros_runtime_result_t pm_mock_grant_from(
    void *ctx, micros_endpoint_t ep, micros_grant_t g, uint64_t off, uintptr_t dst, size_t len
)
{
    (void)ctx; (void)ep; (void)g;
    if (off + len > g_pm_grant.len) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    memcpy((void *)dst, g_pm_grant.buf + off, len);
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t pm_mock_grant_to(
    void *ctx, micros_endpoint_t ep, micros_grant_t g, uint64_t off, uintptr_t src, size_t len
)
{
    (void)ctx; (void)ep; (void)g;
    if (off + len > sizeof(g_pm_grant.buf)) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    memcpy(g_pm_grant.buf + off, (const void *)src, len);
    g_pm_grant.len = off + len;
    return MICROS_SYSCALL_ABI_OK;
}

static micros_runtime_result_t pm_mock_vfs_state_err_call(
    void *ctx,
    micros_endpoint_t target,
    struct micros_ipc_message *message
)
{
    int *count = ctx;
    uint32_t cmd = rd32(&message->payload[4]);

    ++(*count);
    memset(message, 0, sizeof(*message));
    message->source = target;
    message->type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
    wr32(&message->payload[0], MICROS_VFS_PROTOCOL_VERSION);
    wr32(&message->payload[4], cmd);
    wr32(&message->payload[8], (uint32_t)MICROS_VFS_CONTROL_RESULT_STATE);
    return MICROS_SYSCALL_ABI_OK;
}

struct pm_mock_vfs_ok_ctx {
    int unshare_net_calls;
    int unshare_mnt_net_calls;
    int set_net_calls;
    int sync_proc_calls;
    uint8_t cur_mnt;
    uint8_t cur_net;
};

static micros_runtime_result_t pm_mock_vfs_container_ok_call(
    void *ctx,
    micros_endpoint_t target,
    struct micros_ipc_message *message
)
{
    struct pm_mock_vfs_ok_ctx *st = ctx;
    uint32_t cmd = rd32(&message->payload[4]);
    uint32_t op = rd32(&message->payload[8]);
    uint32_t arg1 = rd32(&message->payload[16]);
    uint64_t out0 = 0U;

    if (cmd == MICROS_VFS_CONTROL_SYNC_CONTAINER) {
        if (op == MICROS_VFS_CONTAINER_UNSHARE_MNT) {
            st->cur_mnt = 2U;
            if (arg1 == 1U) {
                ++st->unshare_mnt_net_calls;
                st->cur_net = 2U;
                out0 = (uint64_t)st->cur_mnt | ((uint64_t)st->cur_net << 8);
            } else {
                out0 = st->cur_mnt;
            }
        } else if (op == MICROS_VFS_CONTAINER_UNSHARE_NET) {
            ++st->unshare_net_calls;
            st->cur_net = 1U;
            out0 = st->cur_net;
        } else if (op == MICROS_VFS_CONTAINER_SET_NET_NS) {
            ++st->set_net_calls;
            st->cur_net = (uint8_t)arg1;
            out0 = st->cur_net;
        } else if (op == MICROS_VFS_CONTAINER_SYNC_PROC) {
            ++st->sync_proc_calls;
            out0 = (uint64_t)st->cur_mnt | ((uint64_t)st->cur_net << 8);
        }
    }
    memset(message, 0, sizeof(*message));
    message->source = target;
    message->type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
    wr32(&message->payload[0], MICROS_VFS_PROTOCOL_VERSION);
    wr32(&message->payload[4], cmd);
    wr32(&message->payload[8], (uint32_t)MICROS_VFS_CONTROL_RESULT_OK);
    wr32(&message->payload[16], (uint32_t)(out0 & UINT64_C(0xffffffff)));
    wr32(&message->payload[20], (uint32_t)(out0 >> 32));
    return MICROS_SYSCALL_ABI_OK;
}

static bool test_pm_namespaces_and_cgroups(void)
{
    static struct micros_pm_table table;
    static struct micros_pm_coordinator coord;
    struct micros_pm_coordinator_bindings bindings = {
        .self = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 1U),
        .vm = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 2U),
        .vfs = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 3U),
    };
    const struct micros_pm_coordinator_backend backend = {
        .grant_copy_from = pm_mock_grant_from,
        .grant_copy_to = pm_mock_grant_to,
    };
    micros_endpoint_t init_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    micros_endpoint_t root_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 8U);
    micros_endpoint_t user_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 9U);
    micros_endpoint_t c1_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 10U);
    micros_endpoint_t c2_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 11U);
    micros_endpoint_t c3_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 12U);
    struct micros_pm_process_handle init_h = {0}, root_h = {0}, user_h = {0};
    struct micros_pm_process_handle c1_h = {0}, c2_h = {0}, c3_h = {0};
    struct micros_pm_command_name cmd_init = {.length = 4U, .bytes = "init"};
    struct micros_pm_command_name cmd_app = {.length = 3U, .bytes = "app"};
    struct pm_spawn_activation_plan aplan;
    struct micros_ipc_message msg = {0};
    struct micros_pm_coordinator_response resp = {0};
    uint64_t init_pid = 0U, dummy_tok = 0U;

    CHECK(micros_pm_table_initialize(&table) == MICROS_PM_MODEL_OK);
    CHECK(micros_pm_coordinator_initialize(&coord, &table, &bindings) == MICROS_PM_COORDINATOR_OK);
    table.runtime_enabled = true;
    CHECK(micros_pm_begin_init_named(&table, &cmd_init, &init_h, &init_pid) == MICROS_PM_MODEL_OK);
    table.records[init_h.slot].spawn_stage = MICROS_PM_SPAWN_PM_VFS_COMMITTED;
    table.records[init_h.slot].spawn.kernel_transaction = 1U;
    table.records[init_h.slot].spawn.vfs_image_token = 1U;
    table.records[init_h.slot].spawn.vm_load_token = 100U;
    table.records[init_h.slot].spawn.mapping_generation = 1U;
    table.records[init_h.slot].spawn.vfs_descriptor_token = 1U;
    table.records[init_h.slot].spawn.kernel_prepared_token = 1U;
    table.records[init_h.slot].spawn.pm_vfs_commit_token = 1U;
    table.records[init_h.slot].spawn.prepared_endpoint = init_ep;
    CHECK(pm_spawn_prepare_activation(&table, init_h, init_ep, &aplan) == MICROS_PM_MODEL_OK);
    pm_spawn_commit_activation(&aplan, &dummy_tok);

    CHECK(micros_pm_fork_complete(&table, init_h, &cmd_app, 2U, root_ep, 200U, 2U, &root_h) == MICROS_PM_MODEL_OK);
    CHECK(micros_pm_fork_complete(&table, init_h, &cmd_app, 3U, user_ep, 300U, 3U, &user_h) == MICROS_PM_MODEL_OK);
    table.records[user_h.slot].ruid = 1000U;
    table.records[user_h.slot].euid = 1000U;
    table.records[user_h.slot].suid = 1000U;
    CHECK(micros_pm_table_validate(&table) == MICROS_PM_MODEL_OK);

    /* Non-root rejected on UNSHARE (EPERM / ACCESS), allowed on GET_INFO. */
    memset(&msg, 0, sizeof(msg));
    msg.source = user_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 1U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_UNSHARE);
    wr32(&msg.payload[8], MICROS_CLONE_NEWUTS);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);

    memset(&msg, 0, sizeof(msg));
    msg.source = user_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 2U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_GET_INFO);
    wr32(&msg.payload[8], 1U);
    wr32(&msg.payload[12], MICROS_UTS_HOSTNAME_MAX);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(strcmp((const char *)g_pm_grant.buf, "micros") == 0);

    /* Root unshares UTS + PID namespaces and sets UTS hostname to "box1". */
    memset(&msg, 0, sizeof(msg));
    msg.source = root_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 3U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_UNSHARE);
    wr32(&msg.payload[8], MICROS_CLONE_NEWUTS | MICROS_CLONE_NEWPID);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(table.container[root_h.slot].uts_ns == 1U && table.container[root_h.slot].pending_pid_ns == 1U);

    memcpy(g_pm_grant.buf, "box1", 4U);
    g_pm_grant.len = 4U;
    memset(&msg, 0, sizeof(msg));
    msg.source = root_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 4U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_SETHOSTNAME);
    wr32(&msg.payload[8], 1U);
    wr32(&msg.payload[12], 4U);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(strcmp(table.uts_ns[1].hostname, "box1") == 0);
    CHECK(strcmp(table.uts_ns[0].hostname, "micros") == 0);

    /* Fork C1 (PID 1 of pid_ns 1), C2 (PID 2 of pid_ns 1), C3 (PID 3 of pid_ns 1). */
    CHECK(micros_pm_fork_complete(&table, root_h, &cmd_app, 4U, c1_ep, 400U, 4U, &c1_h) == MICROS_PM_MODEL_OK);
    CHECK(table.container[c1_h.slot].pid_ns == 1U && table.container[c1_h.slot].ns_pid == 1U);
    CHECK(pm_container_is_ns_init(&table, c1_h.slot));
    CHECK(micros_pm_fork_complete(&table, c1_h, &cmd_app, 5U, c2_ep, 500U, 5U, &c2_h) == MICROS_PM_MODEL_OK);
    CHECK(table.container[c2_h.slot].pid_ns == 1U && table.container[c2_h.slot].ns_pid == 2U);
    CHECK(micros_pm_fork_complete(&table, c2_h, &cmd_app, 6U, c3_ep, 600U, 6U, &c3_h) == MICROS_PM_MODEL_OK);
    CHECK(table.container[c3_h.slot].pid_ns == 1U && table.container[c3_h.slot].ns_pid == 3U);
    CHECK(micros_pm_table_validate(&table) == MICROS_PM_MODEL_OK);

    /* Snapshot from C1 sees ONLY 3 container processes (PIDs 1, 2, 3), while host init sees all 6! */
    {
        uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE];
        uint32_t cnt = 0U;

        CHECK(micros_pm_process_snapshot_build_for_caller(&table, c1_h.slot, page, &cnt)
              == MICROS_PM_MODEL_OK && cnt == 3U);
        struct micros_pm_process_snapshot_record r0, r1;
        memcpy(&r0, page, sizeof(r0));
        memcpy(&r1, page + MICROS_PM_PROCESS_RECORD_SIZE, sizeof(r1));
        CHECK(r0.pid == 1U && r0.parent_pid == 0U && (r0.flags & MICROS_PM_PROCESS_FLAG_REAPER) != 0U);
        CHECK(r1.pid == 2U && r1.parent_pid == 1U);

        CHECK(micros_pm_process_snapshot_build_for_caller(&table, init_h.slot, page, &cnt)
              == MICROS_PM_MODEL_OK && cnt == 6U);

        /* System snapshot (ps -e) inside pid_ns 1 hides kernel/bootstrap services and host! */
        struct micros_kernel_system_snapshot ksnap;
        memset(&ksnap, 0, sizeof(ksnap));
        ksnap.version = MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION;
        ksnap.size = MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE;
        ksnap.record_count = 1U;
        ksnap.records[0].privilege_profile = MICROS_PRIVILEGE_PROFILE_PM;
        ksnap.records[0].endpoint = bindings.self;
        ksnap.records[0].name_length = 2U;
        ksnap.records[0].name[0] = 'p';
        ksnap.records[0].name[1] = 'm';
        CHECK(micros_pm_system_snapshot_build_for_caller(
            &table, c1_h.slot, &ksnap, page, &cnt
        ) == MICROS_PM_MODEL_OK && cnt == 3U);
        CHECK(rd32(&page[0 * MICROS_PM_SYSTEM_RECORD_SIZE + 16]) == 1U);
        CHECK(rd32(&page[1 * MICROS_PM_SYSTEM_RECORD_SIZE + 16]) == 2U);
        CHECK(rd32(&page[2 * MICROS_PM_SYSTEM_RECORD_SIZE + 16]) == 3U);
    }

    /* Security: root process inside non-root pid_ns (c1_ep) cannot mutate cgroups or setns! */
    {
        memcpy(g_pm_grant.buf, "esc", 3U);
        g_pm_grant.len = 3U;
        memset(&msg, 0, sizeof(msg));
        msg.source = c1_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 80U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_CREATE);
        wr32(&msg.payload[8], 1U);
        wr32(&msg.payload[12], 3U);
        CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);

        memset(&msg, 0, sizeof(msg));
        msg.source = c1_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 81U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_SETNS);
        wr32(&msg.payload[8], MICROS_CLONE_NEWUTS);
        wr32(&msg.payload[12], 0U);
        CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);
    }

    /* Exiting C2 reparents orphan C3 to container PID 1 (C1), NOT host init! */
    {
        struct pm_exit_begin_plan plan;
        struct micros_pm_exit_effects fx;
        CHECK(pm_exit_prepare_begin(&table, c2_h, MICROS_PM_EXIT_NORMAL, 0, &plan) == MICROS_PM_MODEL_OK);
        pm_exit_commit_begin(&plan, 99U, &fx);
        CHECK(fx.reparented_count == 1U);
        CHECK(pm_common_handles_equal(table.records[c3_h.slot].parent, c1_h));
    }

    /* Exiting container PID 1 (C1) marks pid_ns 1 init_exited and reparents C3 to host init! */
    {
        struct pm_exit_begin_plan plan;
        struct micros_pm_exit_effects fx;
        CHECK(pm_exit_prepare_begin(&table, c1_h, MICROS_PM_EXIT_NORMAL, 0, &plan) == MICROS_PM_MODEL_OK);
        pm_exit_commit_begin(&plan, 100U, &fx);
        CHECK(table.pid_ns[1].init_exited == 1U);
        CHECK(pm_common_handles_equal(table.records[c3_h.slot].parent, init_h));
        CHECK(!pm_container_can_fork(&table, c3_h.slot));
    }

    /* Cgroup lifecycle: create, pids.max=2, attach, enforce fork limit, delete! */
    memcpy(g_pm_grant.buf, "box", 3U);
    g_pm_grant.len = 3U;
    memset(&msg, 0, sizeof(msg));
    msg.source = root_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 5U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_CREATE);
    wr32(&msg.payload[8], 1U);
    wr32(&msg.payload[12], 3U);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);

    /* Duplicate create rejected with BUSY (EEXIST). */
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY);

    /* Set pids.max = 1 on "box". */
    {
        struct micros_cgroup_limit_wire lw;
        memset(&lw, 0, sizeof(lw));
        memcpy(lw.name, "box", 3U);
        lw.limit_kind = MICROS_CGROUP_LIMIT_PIDS_MAX;
        lw.value = 1U;
        memcpy(g_pm_grant.buf, &lw, sizeof(lw));
        g_pm_grant.len = sizeof(lw);
        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 6U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_SET_LIMIT);
        wr32(&msg.payload[8], 1U);
        wr32(&msg.payload[12], sizeof(lw));
        CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    }

    /* Attach root_ep to "box" -> pids_current=1 -> fork rejected & delete rejected BUSY! */
    memcpy(g_pm_grant.buf, "box", 3U);
    g_pm_grant.len = 3U;
    memset(&msg, 0, sizeof(msg));
    msg.source = root_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 7U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_ATTACH);
    wr32(&msg.payload[8], 1U);
    wr32(&msg.payload[12], 3U);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(table.cgroups[1].pids_current == 1U);
    CHECK(!pm_container_can_fork(&table, root_h.slot));
    CHECK(table.cgroups[1].pids_events == 1U);

    wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_DELETE);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_BUSY);

    /* Security: uint64_t overflow in memory.max must return MALFORMED, never unlimited! */
    {
        struct micros_cgroup_limit_wire lw;
        memset(&lw, 0, sizeof(lw));
        memcpy(lw.name, "box", 3U);
        lw.limit_kind = MICROS_CGROUP_LIMIT_MEMORY_MAX;
        lw.value = UINT64_MAX;
        memcpy(g_pm_grant.buf, &lw, sizeof(lw));
        g_pm_grant.len = sizeof(lw);
        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 82U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_SET_LIMIT);
        wr32(&msg.payload[8], 1U);
        wr32(&msg.payload[12], sizeof(lw));
        CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_MALFORMED);
    }

    /* Detach root_ep back to "/" -> delete "box" succeeds! */
    memcpy(g_pm_grant.buf, "/", 1U);
    g_pm_grant.len = 1U;
    memset(&msg, 0, sizeof(msg));
    msg.source = root_ep;
    msg.type = MICROS_PM_MESSAGE_CONTAINER;
    msg.reply_token = 84U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_ATTACH);
    wr32(&msg.payload[8], 1U);
    wr32(&msg.payload[12], 1U);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);

    memcpy(g_pm_grant.buf, "box", 3U);
    g_pm_grant.len = 3U;
    wr32(&msg.payload[4], MICROS_PM_CONTAINER_CGROUP_DELETE);
    wr32(&msg.payload[12], 3U);
    CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
          == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);

    /* Lifecycle: failed spawn rollback of first child in pending_pid_ns must NOT brick the namespace! */
    {
        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 83U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_UNSHARE);
        wr32(&msg.payload[8], MICROS_CLONE_NEWPID);
        CHECK(micros_pm_coordinator_container_request(&coord, &backend, NULL, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        uint8_t fresh_pns = table.container[root_h.slot].pending_pid_ns;
        CHECK(fresh_pns >= 2U);

        struct micros_pm_process_handle rb_h = {0};
        uint64_t rb_pid = 0U;
        struct micros_pm_spawn_rollback_action rb_act = {0};
        CHECK(micros_pm_begin_spawn_named(
            &table, root_h, 99U, &cmd_app, &rb_h, &rb_pid
        ) == MICROS_PM_MODEL_OK);
        CHECK(table.pid_ns[fresh_pns].last_ns_pid == 1U);
        CHECK(micros_pm_spawn_rollback_begin(
            &table, rb_h, MICROS_PM_SPAWN_PM_RECORD_RESERVED, 99U, false, &rb_act
        ) == MICROS_PM_MODEL_OK);
        CHECK(table.pid_ns[fresh_pns].init_exited == 0U);
        CHECK(table.pid_ns[fresh_pns].last_ns_pid == 0U);
        CHECK(pm_container_can_fork(&table, root_h.slot));
        CHECK(pm_container_predict_child_ns_pid(&table, root_h.slot, 999U) == 1U);
    }
    /* Stage N14: PM protocol decode + coordinator UNSHARE(CLONE_NEWNET), SETNS(CLONE_NEWNET), and VFS STATE failure rollback! */
    {
        struct micros_pm_request dec;

        /* 1. pm_protocol decode accepts SETNS(CLONE_NEWNET, 1) and rejects out-of-range net_ns >= MICROS_NET_NS_CAPACITY */
        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 84U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_SETNS);
        wr32(&msg.payload[8], MICROS_CLONE_NEWNET);
        wr32(&msg.payload[12], 1U);
        CHECK(micros_pm_decode_request(&msg, &dec) == MICROS_PM_PROTOCOL_OK);

        wr32(&msg.payload[12], MICROS_NET_NS_CAPACITY);
        CHECK(micros_pm_decode_request(&msg, &dec) == MICROS_PM_PROTOCOL_MALFORMED);

        /* 2. Live PM->VFS IPC exchange (non-NULL backend.call -> real pm_coordinator_protocol.c build & decode!)
         *    for UNSHARE(CLONE_NEWNET), UNSHARE(CLONE_NEWNS|CLONE_NEWNET), UNSHARE(CLONE_NEWNET|CLONE_NEWUTS),
         *    and SETNS(1, CLONE_NEWNET) -> SETNS(0, CLONE_NEWNET)! */
        struct pm_mock_vfs_ok_ctx ok_ctx = {0};
        struct micros_pm_coordinator_backend ok_backend = backend;
        ok_backend.call = pm_mock_vfs_container_ok_call;

        /* 2a. unshare(CLONE_NEWNET) -> exercises UNSHARE_NET (op=7) */
        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 840U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_UNSHARE);
        wr32(&msg.payload[8], MICROS_CLONE_NEWNET);
        CHECK(micros_pm_coordinator_container_request(&coord, &ok_backend, &ok_ctx, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        CHECK(table.container[root_h.slot].net_ns == 1U && ok_ctx.unshare_net_calls == 1);

        /* 2b. unshare(CLONE_NEWNS | CLONE_NEWNET) -> exercises packed mnt_ns|(net_ns<<8) output[0] >= 256! */
        wr32(&msg.payload[8], MICROS_CLONE_NEWNS | MICROS_CLONE_NEWNET);
        CHECK(micros_pm_coordinator_container_request(&coord, &ok_backend, &ok_ctx, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        CHECK(table.container[root_h.slot].mnt_ns == 2U
              && table.container[root_h.slot].net_ns == 2U
              && ok_ctx.unshare_mnt_net_calls == 1);

        /* 2c. unshare(CLONE_NEWNET | CLONE_NEWUTS) -> exercises UNSHARE_NET + SYNC_PROC packed reply! */
        wr32(&msg.payload[8], MICROS_CLONE_NEWNET | MICROS_CLONE_NEWUTS);
        CHECK(micros_pm_coordinator_container_request(&coord, &ok_backend, &ok_ctx, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        CHECK(table.container[root_h.slot].net_ns == 1U
              && ok_ctx.unshare_net_calls == 2 && ok_ctx.sync_proc_calls == 1);

        /* 2d. setns(1, CLONE_NEWNET) & setns(0, CLONE_NEWNET) -> exercises SET_NET_NS (op=8) */
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_SETNS);
        wr32(&msg.payload[8], MICROS_CLONE_NEWNET);
        wr32(&msg.payload[12], 1U);
        CHECK(micros_pm_coordinator_container_request(&coord, &ok_backend, &ok_ctx, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        CHECK(table.container[root_h.slot].net_ns == 1U && ok_ctx.set_net_calls == 1);
        uint64_t packed = (uint64_t)rd32(&resp.message.payload[16])
            | ((uint64_t)rd32(&resp.message.payload[20]) << 32);
        CHECK(((packed >> 48) & UINT64_C(0xff)) == 1U);

        wr32(&msg.payload[12], 0U);
        CHECK(micros_pm_coordinator_container_request(&coord, &ok_backend, &ok_ctx, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
        CHECK(table.container[root_h.slot].net_ns == 0U && ok_ctx.set_net_calls == 2);

        /* 3. PM coordinator UNSHARE(CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWUTS) when VFS returns STATE
         *    -> returns PM_RESULT_STATE cleanly (no INVARIANT trap) and leaves uts_ns/mnt_ns/net_ns untouched! */
        int err_calls = 0;
        struct micros_pm_coordinator_backend err_backend = backend;
        err_backend.call = pm_mock_vfs_state_err_call;
        uint8_t saved_uts = table.container[root_h.slot].uts_ns;
        uint8_t saved_mnt = table.container[root_h.slot].mnt_ns;
        uint8_t saved_net = table.container[root_h.slot].net_ns;

        memset(&msg, 0, sizeof(msg));
        msg.source = root_ep;
        msg.type = MICROS_PM_MESSAGE_CONTAINER;
        msg.reply_token = 85U;
        wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
        wr32(&msg.payload[4], MICROS_PM_CONTAINER_UNSHARE);
        wr32(&msg.payload[8], MICROS_CLONE_NEWNS | MICROS_CLONE_NEWNET | MICROS_CLONE_NEWUTS);
        CHECK(micros_pm_coordinator_container_request(&coord, &err_backend, &err_calls, &msg, &resp)
              == MICROS_PM_COORDINATOR_OK);
        CHECK(err_calls == 1);
        CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_STATE);
        CHECK(table.container[root_h.slot].uts_ns == saved_uts
              && table.container[root_h.slot].mnt_ns == saved_mnt
              && table.container[root_h.slot].net_ns == saved_net);
    }
    CHECK(micros_pm_table_validate(&table) == MICROS_PM_MODEL_OK);
    return true;
}

int main(void)
{
    if (!test_vm_cgroup_memory_and_oom()) {
        return 1;
    }
    if (!test_vfs_mount_ns_and_proc()) {
        return 1;
    }
    if (!test_pm_namespaces_and_cgroups()) {
        return 1;
    }
    printf("container_test: PASS\n");
    return 0;
}
