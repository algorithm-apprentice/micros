#include "micros/sandbox.h"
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

/* ---------- 1. Portable promise & unveil-perm parsers ---------- */

static bool test_sandbox_parsers(void)
{
    uint32_t mask = 0U;
    uint8_t perms = 0U;

    CHECK(micros_sandbox_parse_promises("stdio rpath wpath", &mask));
    CHECK(mask == (MICROS_PLEDGE_STDIO | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_WPATH));

    CHECK(micros_sandbox_parse_promises("stdio,inet,prot_exec,error", &mask));
    CHECK(mask == (MICROS_PLEDGE_STDIO | MICROS_PLEDGE_INET | MICROS_PLEDGE_PROT_EXEC | MICROS_PLEDGE_ERROR));

    CHECK(micros_sandbox_parse_promises("dns ps", &mask));
    CHECK(mask == (MICROS_PLEDGE_INET | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_VMINFO));

    CHECK(micros_sandbox_parse_promises("", &mask) && mask == 0U);
    CHECK(!micros_sandbox_parse_promises("stdio bogus_promise", &mask));

    CHECK(micros_sandbox_parse_unveil_perms("rwxc", &perms) && perms == MICROS_UNVEIL_MASK);
    CHECK(micros_sandbox_parse_unveil_perms("r", &perms) && perms == MICROS_UNVEIL_READ);
    CHECK(micros_sandbox_parse_unveil_perms("", &perms) && perms == 0U);
    CHECK(!micros_sandbox_parse_unveil_perms("rwz", &perms));
    return true;
}

/* ---------- 2. VM PROT_EXEC pledge enforcement ---------- */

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

static enum micros_syscall_abi_result vm_mock_ok_tbl(void *c, micros_endpoint_t e, uint32_t m, uint64_t p)
{
    (void)c; (void)e; (void)m; (void)p; return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_map(void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t pr, uint32_t fl)
{
    (void)c; (void)e; (void)v; (void)p; (void)pr; (void)fl; return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_prot(void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t pr)
{
    (void)c; (void)e; (void)v; (void)p; (void)pr; return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result vm_mock_ok_unmap(void *c, micros_endpoint_t e, uint64_t v, uint64_t p, uint32_t fl)
{
    (void)c; (void)e; (void)v; (void)p; (void)fl; return MICROS_SYSCALL_ABI_OK;
}

static bool test_vm_prot_exec_pledge(void)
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
    };
    micros_endpoint_t ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 5U);
    struct micros_ipc_message req, rep;
    struct micros_vm_user_reply reply;
    uint64_t addr = 0U;

    micros_vm_region_store_init(&store);

    /* Activate strict pledge without PROT_EXEC */
    CHECK(micros_vm_dynamic_set_sandbox(&store, 5U, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE, MICROS_PLEDGE_STDIO));

    /* RW anon mmap succeeds */
    micros_vm_user_encode_mmap(
        0U, 4096U,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = ep;
    req.reply_token = 1U;
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply));
    CHECK(reply.result == MICROS_VM_USER_RESULT_OK && reply.address >= MICROS_VM_DYNAMIC_BASE);
    addr = reply.address;

    /* RX mmap rejected with SANDBOX (strict kill) */
    micros_vm_user_encode_mmap(
        0U, 4096U,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &req
    );
    req.source = ep;
    req.reply_token = 2U;
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply));
    CHECK(reply.result == MICROS_VM_USER_RESULT_SANDBOX);

    /* mprotect -> RX rejected with SANDBOX (strict kill) */
    micros_vm_user_encode_mprotect(addr, 4096U, MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC, &req);
    req.source = ep;
    req.reply_token = 3U;
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply));
    CHECK(reply.result == MICROS_VM_USER_RESULT_SANDBOX);

    /* PLEDGE_ERROR mode returns ACCESS (EACCES/EPERM) instead of SANDBOX */
    CHECK(micros_vm_dynamic_set_sandbox(
        &store, 5U, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE, MICROS_PLEDGE_STDIO | MICROS_PLEDGE_ERROR
    ));
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply));
    CHECK(reply.result == MICROS_VM_USER_RESULT_ACCESS);

    /* With MICROS_PLEDGE_PROT_EXEC, mprotect(RX) succeeds */
    CHECK(micros_vm_dynamic_set_sandbox(
        &store, 5U, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE, MICROS_PLEDGE_STDIO | MICROS_PLEDGE_PROT_EXEC
    ));
    micros_vm_dynamic_handle_user_message(&store, &be, NULL, &req, &rep);
    CHECK(micros_vm_user_decode_reply(&rep, &reply));
    CHECK(reply.result == MICROS_VM_USER_RESULT_OK);

    return true;
}

/* ---------- 3. VFS pledge + unveil + symlink/dotdot/openat + NO_NEW_PRIVS ---------- */

struct vfs_sb_harness {
    struct vfs_core_test_context vfs;
    struct micros_vfs_io io;
    uint64_t pm_events;
};

static struct vfs_sb_harness *g_sb_h;

static bool harness_notify_pm(void *ctx, uint64_t events)
{
    (void)ctx;
    if (g_sb_h != NULL) {
        g_sb_h->pm_events |= events;
    }
    return true;
}

static bool init_vfs_sb(struct vfs_sb_harness *h)
{
    size_t pslot = 0U;

    memset(h, 0, sizeof(*h));
    g_sb_h = h;
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    CHECK(vfs_find_process(&h->vfs.state, h->vfs.application_endpoint, &pslot));
    h->vfs.state.processes[pslot].semantic_pid = 42U;
    h->io = h->vfs.fixture.io;
    h->io.notify_pm = harness_notify_pm;
    return true;
}

static bool add_grant(
    struct vfs_sb_harness *h,
    micros_endpoint_t ep,
    const void *buf,
    size_t len,
    uint32_t perm,
    micros_grant_t *out
)
{
    *out = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, perm, (const uint8_t *)buf, len
    );
    return *out != MICROS_GRANT_NONE;
}

static bool dispatch_path(
    struct vfs_sb_harness *h,
    micros_endpoint_t ep,
    uint32_t type,
    const char *path,
    uint32_t open_flags,
    uint32_t mode,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, type);
    micros_grant_t g = MICROS_GRANT_NONE;
    size_t plen = strlen(path) + 1U;

    CHECK(add_grant(h, ep, path, plen, MICROS_GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.grant = g;
    req.path_length = (uint32_t)plen;
    req.open_flags = open_flags;
    req.mode = mode;
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, act) == MICROS_VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return true;
}

static bool dispatch_unveil(
    struct vfs_sb_harness *h,
    micros_endpoint_t ep,
    const char *path,
    uint32_t perms,
    uint32_t flags,
    struct micros_vfs_result_action *act
)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_UNVEIL);
    micros_grant_t g = MICROS_GRANT_NONE;

    req.source = ep;
    req.mode = perms;
    req.command = flags;
    if (path != NULL) {
        size_t plen = strlen(path) + 1U;
        CHECK(add_grant(h, ep, path, plen, MICROS_GRANT_PERMISSION_READ, &g));
        req.grant = g;
        req.path_length = (uint32_t)plen;
    }
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, act) == MICROS_VFS_CORE_OK);
    if (g != MICROS_GRANT_NONE) {
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    }
    return true;
}

static bool sync_vfs_sandbox(
    struct vfs_sb_harness *h,
    micros_endpoint_t target,
    uint32_t flags,
    uint32_t promises,
    uint32_t exec_promises
)
{
    struct micros_vfs_control_request creq = {
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_SYNC_SANDBOX,
        .source = h->vfs.state.pm_endpoint,
        .reply_token = 50U,
        .lifecycle_token = MICROS_VFS_SYNC_SANDBOX_SET | ((uint64_t)target << 32),
        .semantic_pid = (uint64_t)flags | ((uint64_t)promises << 32),
        .image_token = (uint64_t)exec_promises,
    };
    struct micros_vfs_control_result_action cact = {0};

    CHECK(micros_vfs_handle_control(&h->vfs.state, &creq, &h->io, &cact) == MICROS_VFS_CORE_OK);
    CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK);
    return true;
}

static bool close_fd(struct vfs_sb_harness *h, micros_endpoint_t ep, uint32_t fd)
{
    struct micros_vfs_request req = vfs_core_test_request(&h->vfs, MICROS_VFS_MESSAGE_CLOSE);
    struct micros_vfs_result_action act = {0};

    req.source = ep;
    req.descriptor = fd;
    CHECK(micros_vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == MICROS_VFS_CORE_OK);
    CHECK(act.result == MICROS_VFS_RESULT_OK);
    return true;
}

static bool test_vfs_unveil_and_pledge(void)
{
    static struct vfs_sb_harness h;
    struct micros_vfs_result_action act;
    micros_endpoint_t ep;
    size_t pslot = 0U;

    CHECK(init_vfs_sb(&h));
    ep = h.vfs.application_endpoint;
    CHECK(vfs_find_process(&h.vfs.state, ep, &pslot));

    /* Create /tmp, /tmp/ro, /etc, /etc/secret, /tmp/ro/data, and symlink /tmp/esc -> /etc/secret */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_MKDIR, "/tmp", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_MKDIR, "/tmp/ro", 0U, 0755U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_MKDIR, "/etc", 0U, 0755U, &act)
          && (act.result == MICROS_VFS_RESULT_OK || act.result == MICROS_VFS_RESULT_EXISTS));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/etc/secret",
                        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ro/data",
                        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));

    /* Symlink /tmp/esc -> /etc/secret */
    {
        uint8_t pair[64];
        const char *t = "/etc/secret";
        const char *l = "/tmp/esc";
        size_t tlen = strlen(t) + 1U;
        size_t llen = strlen(l) + 1U;
        micros_grant_t g = MICROS_GRANT_NONE;
        struct micros_vfs_request req = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SYMLINK);

        memcpy(pair, t, tlen);
        memcpy(pair + tlen, l, llen);
        CHECK(add_grant(&h, ep, pair, tlen + llen, MICROS_GRANT_PERMISSION_READ, &g));
        req.source = ep;
        req.grant = g;
        req.path_length = (uint32_t)tlen;
        req.count = (uint32_t)llen;
        CHECK(micros_vfs_handle_request(&h.vfs.state, &req, &h.io, &act) == MICROS_VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, g));
        CHECK(act.result == MICROS_VFS_RESULT_OK);
    }

    /* Unveil /tmp (rwc), /tmp/ro (r), /dev/null (rw), /proc/self (r), then lock! */
    CHECK(dispatch_unveil(&h, ep, "/tmp", MICROS_UNVEIL_READ | MICROS_UNVEIL_WRITE | MICROS_UNVEIL_CREATE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_unveil(&h, ep, "/tmp/ro", MICROS_UNVEIL_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_unveil(&h, ep, "/dev/null", MICROS_UNVEIL_READ | MICROS_UNVEIL_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(dispatch_unveil(&h, ep, "/proc/self", MICROS_UNVEIL_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);

    /* Monotonicity: trying to widen /tmp/ro from 'r' to 'rw' MUST fail with EPERM */
    CHECK(dispatch_unveil(&h, ep, "/tmp/ro", MICROS_UNVEIL_READ | MICROS_UNVEIL_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);

    /* Lock unveil table */
    CHECK(dispatch_unveil(&h, ep, NULL, 0U, MICROS_UNVEIL_FLAG_LOCK, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    /* Further unveil calls fail with EPERM */
    CHECK(dispatch_unveil(&h, ep, "/etc", MICROS_UNVEIL_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);

    /* Allowed: create & open inside /tmp */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ok.txt",
                        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));

    /* Allowed: read /tmp/ro/data; DENIED (EACCES): write /tmp/ro/data, O_EXEC, and rmdir(/tmp/ro)! */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ro/data", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ro/data", MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ro/data", MICROS_VFS_OPEN_EXEC, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_RMDIR, "/tmp/ro", 0U, 0U, &act)
          && act.result == MICROS_VFS_RESULT_ACCESS);

    /* DENIED (ENOENT): /etc/secret, /tmp/../etc/secret, and symlink /tmp/esc -> /etc/secret! */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/etc/secret", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/../etc/secret", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/esc", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    /* Virtual path unveil: /dev/null allowed, /dev/urandom and /proc/self/.. escapes DENIED (ENOENT)! */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/dev/null", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/dev/urandom", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/self/../../dev/urandom", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/self/../version", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);
    {
        /* statvfs on non-unveiled /proc/version must also fail with NOT_FOUND! */
        uint8_t svbuf[128] = {0};
        micros_grant_t sg = MICROS_GRANT_NONE;
        struct micros_vfs_request svreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_STATVFS);
        const char *vp = "/proc/version";
        size_t vlen = strlen(vp) + 1U;

        memcpy(svbuf, vp, vlen);
        CHECK(add_grant(&h, ep, svbuf, sizeof(struct micros_vfs_statvfs),
                        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &sg));
        svreq.source = ep;
        svreq.grant = sg;
        svreq.path_length = (uint32_t)vlen;
        svreq.count = sizeof(struct micros_vfs_statvfs);
        CHECK(micros_vfs_handle_request(&h.vfs.state, &svreq, &h.io, &act) == MICROS_VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, sg));
        CHECK(act.result == MICROS_VFS_RESULT_NOT_FOUND);
    }

    /* /proc/self/status is unveiled and reports Sandbox + unveil=4/locked! */
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/self/status", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    {
        uint32_t fd = act.descriptor;
        char sbuf[512];
        micros_grant_t rg = MICROS_GRANT_NONE;
        struct micros_vfs_request rreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_READ);

        memset(sbuf, 0, sizeof(sbuf));
        CHECK(add_grant(&h, ep, sbuf, sizeof(sbuf) - 1U, MICROS_GRANT_PERMISSION_WRITE, &rg));
        rreq.source = ep;
        rreq.descriptor = fd;
        rreq.grant = rg;
        rreq.count = (uint32_t)(sizeof(sbuf) - 1U);
        CHECK(micros_vfs_handle_request(&h.vfs.state, &rreq, &h.io, &act) == MICROS_VFS_CORE_OK);
        CHECK(act.result == MICROS_VFS_RESULT_OK && act.transferred_count > 0U);
        {
            uint8_t *gb = vfs_test_fixture_application_bytes(&h.vfs.fixture, rg);
            CHECK(gb != NULL && act.transferred_count < sizeof(sbuf));
            memcpy(sbuf, gb, (size_t)act.transferred_count);
            sbuf[act.transferred_count] = '\0';
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, rg));
        CHECK(strstr(sbuf, "NoNewPrivs:") != NULL);
        CHECK(strstr(sbuf, "Sandbox:\tflags=0x") != NULL);
        CHECK(strstr(sbuf, "0x0x") == NULL);
        CHECK(strstr(sbuf, "unveil=4/locked") != NULL);
        CHECK(close_fd(&h, ep, fd));
    }

    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

    /* Test VFS pledge(stdio | tmppath | error) -> /tmp ok, /etc/nonexistent -> PERM (no oracle!), /tmp/nonexistent -> ENOENT! */
    CHECK(sync_vfs_sandbox(
        &h, ep, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
        MICROS_PLEDGE_STDIO | MICROS_PLEDGE_TMPPATH | MICROS_PLEDGE_ERROR, 0U
    ));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ok.txt", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/etc/nonexistent", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/nonexistent", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_NOT_FOUND);

    /* Test VFS pledge(stdio | vminfo | error): read-only /proc/meminfo allowed for sysinfo(2),
     * while other /proc paths, writable /proc/meminfo, and regular FS paths are denied! */
    CHECK(sync_vfs_sandbox(
        &h, ep, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
        MICROS_PLEDGE_STDIO | MICROS_PLEDGE_VMINFO | MICROS_PLEDGE_ERROR, 0U
    ));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/meminfo", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(&h, ep, act.descriptor));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/meminfo",
                        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/proc/self/status", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/tmp/ok.txt", MICROS_VFS_OPEN_READ, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);

    /* Canonical /proc write check: //proc/sys/kernel/randomize_va_space and /dev/../proc/net/ctl require ADMIN! */
    CHECK(sync_vfs_sandbox(
        &h, ep, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
        MICROS_PLEDGE_STDIO | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_WPATH | MICROS_PLEDGE_ERROR, 0U
    ));
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "//proc/sys/kernel/randomize_va_space",
                        MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(dispatch_path(&h, ep, MICROS_VFS_MESSAGE_OPEN, "/dev/../proc/net/ctl",
                        MICROS_VFS_OPEN_WRITE, 0U, &act)
          && act.result == MICROS_VFS_RESULT_PERM);
    CHECK(sync_vfs_sandbox(
        &h, ep, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
        MICROS_PLEDGE_STDIO | MICROS_PLEDGE_TMPPATH | MICROS_PLEDGE_ERROR, 0U
    ));

    /* Socket(AF_INET) fails with ACCESS in error mode */
    {
        struct micros_vfs_request sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep;
        sreq.command = MICROS_VFS_SOCKET_CREATE;
        sreq.descriptor = MICROS_VFS_AF_INET;
        sreq.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(micros_vfs_handle_request(&h.vfs.state, &sreq, &h.io, &act) == MICROS_VFS_CORE_OK);
        CHECK(act.result == MICROS_VFS_RESULT_PERM);
        CHECK((h.pm_events & MICROS_VFS_PM_EVENT_SANDBOX) == 0U);
    }

    /* Strict pledge without ERROR -> SANDBOX + MICROS_VFS_PM_EVENT_SANDBOX + POP_KILL returns ep! */
    CHECK(sync_vfs_sandbox(&h, ep, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE, MICROS_PLEDGE_STDIO, 0U));
    {
        struct micros_vfs_request sreq = vfs_core_test_request(&h.vfs, MICROS_VFS_MESSAGE_SOCKET);
        sreq.source = ep;
        sreq.command = MICROS_VFS_SOCKET_CREATE;
        sreq.descriptor = MICROS_VFS_AF_INET;
        sreq.argument = MICROS_VFS_SOCK_STREAM;
        CHECK(micros_vfs_handle_request(&h.vfs.state, &sreq, &h.io, &act) == MICROS_VFS_CORE_OK);
        CHECK(act.result == MICROS_VFS_RESULT_SANDBOX);
        CHECK((h.pm_events & MICROS_VFS_PM_EVENT_SANDBOX) != 0U);

        struct micros_vfs_control_request pop_req = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_SYNC_SANDBOX,
            .source = h.vfs.state.pm_endpoint,
            .reply_token = 55U,
            .lifecycle_token = MICROS_VFS_SYNC_SANDBOX_POP_KILL,
        };
        struct micros_vfs_control_result_action cact = {0};
        CHECK(micros_vfs_handle_control(&h.vfs.state, &pop_req, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == (uint64_t)ep);

        /* Second pop is empty */
        CHECK(micros_vfs_handle_control(&h.vfs.state, &pop_req, &h.io, &cact) == MICROS_VFS_CORE_OK);
        CHECK(cact.result == MICROS_VFS_CONTROL_RESULT_OK && cact.descriptor_token == 0U);
    }

    CHECK(micros_vfs_state_validate(&h.vfs.state) == MICROS_VFS_CORE_OK);

    /* Symlink-to-file unveil resolution (Finding 11) + pre-opened /proc write ADMIN check (Finding 1c) */
    {
        static struct vfs_sb_harness h2;
        CHECK(init_vfs_sb(&h2));
        micros_endpoint_t ep2 = h2.vfs.application_endpoint;

        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_MKDIR, "/tmp", 0U, 0755U, &act)
              && (act.result == MICROS_VFS_RESULT_OK || act.result == MICROS_VFS_RESULT_EXISTS));
        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_MKDIR, "/etc", 0U, 0755U, &act)
              && (act.result == MICROS_VFS_RESULT_OK || act.result == MICROS_VFS_RESULT_EXISTS));
        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_OPEN, "/etc/secret",
                            MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        CHECK(close_fd(&h2, ep2, act.descriptor));

        /* Pre-open /proc/sys/kernel/randomize_va_space before pledge, then write under pledge(stdio error) -> PERM */
        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_OPEN, "/proc/sys/kernel/randomize_va_space",
                            MICROS_VFS_OPEN_WRITE, 0U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        uint32_t aslr_fd = act.descriptor;
        CHECK(sync_vfs_sandbox(
            &h2, ep2, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
            MICROS_PLEDGE_STDIO | MICROS_PLEDGE_TMPPATH | MICROS_PLEDGE_ERROR, 0U
        ));
        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_UNLINK, "/dev/null", 0U, 0U, &act)
              && act.result == MICROS_VFS_RESULT_PERM);
        CHECK(sync_vfs_sandbox(
            &h2, ep2, MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE,
            MICROS_PLEDGE_STDIO | MICROS_PLEDGE_ERROR, 0U
        ));
        {
            uint8_t zero_b[2] = {'0', '\n'};
            micros_grant_t wg = MICROS_GRANT_NONE;
            struct micros_vfs_request wreq = vfs_core_test_request(&h2.vfs, MICROS_VFS_MESSAGE_WRITE);

            CHECK(add_grant(&h2, ep2, zero_b, sizeof(zero_b), MICROS_GRANT_PERMISSION_READ, &wg));
            wreq.source = ep2;
            wreq.descriptor = aslr_fd;
            wreq.grant = wg;
            wreq.count = sizeof(zero_b);
            CHECK(micros_vfs_handle_request(&h2.vfs.state, &wreq, &h2.io, &act) == MICROS_VFS_CORE_OK);
            CHECK(vfs_test_fixture_revoke_application_grant(&h2.vfs.fixture, wg));
            CHECK(act.result == MICROS_VFS_RESULT_PERM);
        }
        CHECK(close_fd(&h2, ep2, aslr_fd));

        /* Symlink /tmp/ln_sec -> /etc/secret: unveil("/tmp/ln_sec", "r") anchors resolved (/etc, "secret")! */
        CHECK(sync_vfs_sandbox(&h2, ep2, 0U, 0U, 0U));
        {
            uint8_t pair[64] = {0};
            const char *t = "/etc/secret";
            const char *l = "/tmp/ln_sec";
            size_t tlen = strlen(t) + 1U;
            size_t llen = strlen(l) + 1U;
            micros_grant_t g = MICROS_GRANT_NONE;
            struct micros_vfs_request req = vfs_core_test_request(&h2.vfs, MICROS_VFS_MESSAGE_SYMLINK);

            memcpy(pair, t, tlen);
            memcpy(pair + tlen, l, llen);
            CHECK(add_grant(&h2, ep2, pair, tlen + llen, MICROS_GRANT_PERMISSION_READ, &g));
            req.source = ep2;
            req.grant = g;
            req.path_length = (uint32_t)tlen;
            req.count = (uint32_t)llen;
            CHECK(micros_vfs_handle_request(&h2.vfs.state, &req, &h2.io, &act) == MICROS_VFS_CORE_OK);
            CHECK(vfs_test_fixture_revoke_application_grant(&h2.vfs.fixture, g));
            CHECK(act.result == MICROS_VFS_RESULT_OK);
        }
        CHECK(dispatch_unveil(&h2, ep2, "/tmp/ln_sec", MICROS_UNVEIL_READ, 0U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        CHECK(dispatch_unveil(&h2, ep2, NULL, 0U, MICROS_UNVEIL_FLAG_LOCK, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        CHECK(dispatch_path(&h2, ep2, MICROS_VFS_MESSAGE_OPEN, "/tmp/ln_sec", MICROS_VFS_OPEN_READ, 0U, &act)
              && act.result == MICROS_VFS_RESULT_OK);
        CHECK(close_fd(&h2, ep2, act.descriptor));
        CHECK(micros_vfs_state_validate(&h2.vfs.state) == MICROS_VFS_CORE_OK);
    }
    return true;
}

/* ---------- 4. PM sandbox monotonicity, NO_NEW_PRIVS, and pledge enforcement ---------- */

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool test_pm_sandbox_policy(void)
{
    static struct micros_pm_table table;
    static struct micros_pm_coordinator coord;
    struct micros_pm_coordinator_bindings bindings = {
        .self = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 1U),
        .vm = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 2U),
        .vfs = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 3U),
    };
    micros_endpoint_t init_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 7U);
    micros_endpoint_t proc_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 8U);
    struct micros_ipc_message msg = {0};
    struct micros_pm_coordinator_response resp = {0};
    struct micros_pm_process_handle init_h = {0}, child_h = {0};
    struct micros_pm_command_name cmd_init = {.length = 4U, .bytes = "init"};
    struct micros_pm_command_name cmd_app = {.length = 3U, .bytes = "app"};
    struct pm_spawn_activation_plan aplan;
    uint64_t init_pid = 0, dummy_tok = 0;
    bool blocked = false;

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
    CHECK(micros_pm_fork_complete(&table, init_h, &cmd_app, 2U, proc_ep, 200U, 2U, &child_h) == MICROS_PM_MODEL_OK);
    table.records[child_h.slot].ruid = 1000U;
    table.records[child_h.slot].euid = 1000U;
    table.records[child_h.slot].suid = 1000U;
    uint16_t cslot = child_h.slot;

    /* Initial GET returns flags=0 */
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_SANDBOX;
    msg.reply_token = 1U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_SANDBOX_OP_GET);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK(resp.kind == MICROS_PM_COORDINATOR_RESPONSE_REPLY);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(pm_common_read_u64_le(&resp.message.payload[16]) == 0U);

    /* Non-root pledge("stdio exec error", "stdio error") auto-latches NO_NEW_PRIVS */
    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_SANDBOX;
    msg.reply_token = 2U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_SANDBOX_OP_PLEDGE);
    wr32(&msg.payload[8], MICROS_PM_SANDBOX_PLEDGE_SET_CUR | MICROS_PM_SANDBOX_PLEDGE_SET_EXEC);
    pm_common_write_u64_le(&msg.payload[16], MICROS_PLEDGE_STDIO | MICROS_PLEDGE_EXEC | MICROS_PLEDGE_ERROR);
    pm_common_write_u64_le(&msg.payload[24], MICROS_PLEDGE_STDIO | MICROS_PLEDGE_ERROR);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(pm_sandbox_blocks_setid(&table, cslot));
    CHECK((table.sandbox[cslot].flags & MICROS_SANDBOX_FLAG_NO_NEW_PRIVS) != 0U);

    /* Widening promises MUST fail with ACCESS (EPERM) */
    pm_common_write_u64_le(&msg.payload[16], MICROS_PLEDGE_STDIO | MICROS_PLEDGE_PROC | MICROS_PLEDGE_ERROR);
    wr32(&msg.payload[8], MICROS_PM_SANDBOX_PLEDGE_SET_CUR);
    pm_common_write_u64_le(&msg.payload[24], 0U);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);

    /* Enforcement: FORK blocked (needs PROC), EXEC allowed, KILL(self) allowed, KILL(other) blocked */
    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_FORK;
    msg.reply_token = 3U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked && (int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);

    msg.type = MICROS_PM_MESSAGE_EXEC;
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(!blocked);

    /* SPAWN requires BOTH PROC and EXEC -> blocked under STDIO | EXEC! */
    msg.type = MICROS_PM_MESSAGE_SPAWN;
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);

    /* RLIMIT GET allowed under STDIO, RLIMIT SET requires PROC -> blocked! */
    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_RLIMIT;
    msg.reply_token = 4U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_RLIMIT_GET);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(!blocked);
    wr32(&msg.payload[4], MICROS_PM_RLIMIT_SET);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);

    /* LOAD_INFO: full telemetry (flags=0) requires VMINFO -> blocked; SYSCONF subset allowed under STDIO! */
    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_LOAD_INFO;
    msg.reply_token = 44U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], 0U);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);
    wr32(&msg.payload[4], MICROS_PM_LOAD_INFO_FLAG_SYSCONF);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(!blocked);

    /* SIGQUEUE payload layout: si_code at [8..11], target_pid at [16..23] */
    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_SIGQUEUE;
    msg.reply_token = 5U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[8], UINT32_C(0xffffffff)); /* si_code = -1 (SI_QUEUE) */
    pm_common_write_u64_le(&msg.payload[16], 2U); /* self pid */
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(!blocked);
    wr32(&msg.payload[8], 0U); /* si_code = 0 */
    pm_common_write_u64_le(&msg.payload[16], 99U); /* other pid */
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);

    memset(&msg, 0, sizeof(msg));
    msg.source = proc_ep;
    msg.reply_token = 6U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    msg.type = MICROS_PM_MESSAGE_KILL;
    pm_common_write_u64_le(&msg.payload[8], 2U); /* self pid */
    wr32(&msg.payload[16], MICROS_PM_KILL_TARGET_PID);
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(!blocked);

    pm_common_write_u64_le(&msg.payload[8], 99U); /* other pid */
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);

    /* Fork inherits sandbox state verbatim */
    struct micros_pm_process_handle grand_h = {0};
    micros_endpoint_t grand_ep = (micros_endpoint_t)((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 9U);
    CHECK(micros_pm_fork_complete(&table, child_h, &cmd_app, 3U, grand_ep, 300U, 3U, &grand_h) == MICROS_PM_MODEL_OK);
    CHECK(table.sandbox[grand_h.slot].flags == table.sandbox[cslot].flags
          && table.sandbox[grand_h.slot].promises == table.sandbox[cslot].promises
          && table.sandbox[grand_h.slot].exec_promises == table.sandbox[cslot].exec_promises);

    /* Finding 2 regression: narrowing promises without SET_EXEC must clamp exec_promises! */
    table.sandbox[grand_h.slot].promises = MICROS_PLEDGE_STDIO | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_EXEC;
    table.sandbox[grand_h.slot].exec_promises = MICROS_PLEDGE_STDIO | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_EXEC;
    memset(&msg, 0, sizeof(msg));
    msg.source = grand_ep;
    msg.type = MICROS_PM_MESSAGE_SANDBOX;
    msg.reply_token = 7U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_SANDBOX_OP_PLEDGE);
    wr32(&msg.payload[8], MICROS_PM_SANDBOX_PLEDGE_SET_CUR);
    pm_common_write_u64_le(&msg.payload[16], MICROS_PLEDGE_STDIO | MICROS_PLEDGE_EXEC);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK(table.sandbox[grand_h.slot].exec_promises == (MICROS_PLEDGE_STDIO | MICROS_PLEDGE_EXEC));
    /* Trying to set exec_promises wider than current promises MUST fail with ACCESS! */
    wr32(&msg.payload[8], MICROS_PM_SANDBOX_PLEDGE_SET_EXEC);
    pm_common_write_u64_le(&msg.payload[16], 0U);
    pm_common_write_u64_le(&msg.payload[24], MICROS_PLEDGE_STDIO | MICROS_PLEDGE_RPATH | MICROS_PLEDGE_EXEC);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_ACCESS);

    /* NNP_IF_NONROOT does NOT latch for root (init_ep), DOES latch for non-root! */
    memset(&msg, 0, sizeof(msg));
    msg.source = init_ep;
    msg.type = MICROS_PM_MESSAGE_SANDBOX;
    msg.reply_token = 8U;
    wr32(&msg.payload[0], MICROS_PM_PROTOCOL_VERSION);
    wr32(&msg.payload[4], MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS);
    wr32(&msg.payload[8], MICROS_PM_SANDBOX_NNP_IF_NONROOT);
    CHECK(micros_pm_coordinator_sandbox_request(&coord, NULL, NULL, &msg, &resp) == MICROS_PM_COORDINATOR_OK);
    CHECK((int32_t)rd32(&resp.message.payload[8]) == MICROS_PM_RESULT_OK);
    CHECK((table.sandbox[init_h.slot].flags & MICROS_SANDBOX_FLAG_NO_NEW_PRIVS) == 0U);

    /* pm_sandbox_on_exec promotes exec_promises -> promises (dropping EXEC!) */
    CHECK(pm_sandbox_on_exec(&coord, NULL, NULL, cslot) == MICROS_PM_COORDINATOR_OK);
    CHECK(table.sandbox[cslot].promises == (MICROS_PLEDGE_STDIO | MICROS_PLEDGE_ERROR));

    msg.source = proc_ep;
    msg.type = MICROS_PM_MESSAGE_EXEC;
    CHECK(pm_sandbox_enforce_request(&coord, NULL, NULL, &msg, &resp, &blocked) == MICROS_PM_COORDINATOR_OK);
    CHECK(blocked);

    CHECK(micros_pm_table_validate(&table) == MICROS_PM_MODEL_OK);

    return true;
}

int main(void)
{
    if (!test_sandbox_parsers()
        || !test_vm_prot_exec_pledge()
        || !test_vfs_unveil_and_pledge()
        || !test_pm_sandbox_policy()) {
        return 1;
    }
    printf("sandbox_test: PASS\n");
    return 0;
}
