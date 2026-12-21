#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/spawn/spawn_request.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"
#include "servers/vfs/vfs_core.h"
#include "servers/vfs/vfs_elf_interp.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct vfs_aslr_harness {
    struct vfs_core_test_context vfs;
    struct vfs_io io;
    struct vm_maps_snapshot maps;
    uint32_t aslr_mode;
};

static struct vfs_aslr_harness *g_h;

static bool h_query_vm_maps(
    void *ctx,
    endpoint_t target,
    struct vm_maps_snapshot *out
)
{
    (void)ctx;
    (void)target;
    *out = g_h->maps;
    return true;
}

static enum vfs_result h_vm_aslr_ctl(
    void *ctx,
    uint32_t op,
    uint32_t mode,
    uint32_t *mode_out
)
{
    (void)ctx;
    if (op == VM_ASLR_CTL_GET) {
        if (mode_out != NULL) {
            *mode_out = g_h->aslr_mode;
        }
        return VFS_RESULT_OK;
    }
    if (op == VM_ASLR_CTL_SET) {
        if (mode > 2U) {
            return VFS_RESULT_MALFORMED;
        }
        g_h->aslr_mode = mode;
        if (mode_out != NULL) {
            *mode_out = g_h->aslr_mode;
        }
        return VFS_RESULT_OK;
    }
    return VFS_RESULT_MALFORMED;
}

static bool init_harness(struct vfs_aslr_harness *h)
{
    memset(h, 0, sizeof(*h));
    g_h = h;
    CHECK(vfs_core_test_initialize_full(&h->vfs));
    size_t pslot = 0U;
    CHECK(vfs_find_process(&h->vfs.state, h->vfs.application_endpoint, &pslot));
    h->vfs.state.processes[pslot].semantic_pid = 42U;
    h->io = h->vfs.fixture.io;
    h->io.query_vm_maps = h_query_vm_maps;
    h->io.vm_aslr_ctl = h_vm_aslr_ctl;
    h->aslr_mode = 2U;

    h->maps.version = VM_MAPS_VERSION;
    h->maps.size = VM_MAPS_SNAPSHOT_SIZE;
    h->maps.aslr_mode = 2U;
    h->maps.entry_count = 4U;
    h->maps.total_count = 4U;
    h->maps.entries[0] = (struct vm_map_entry){
        .start = UINT64_C(0x40000000),
        .end = UINT64_C(0x40005000),
        .offset = 0U,
        .prot = VM_PROT_READ | VM_PROT_EXEC,
        .flags = VM_MAP_PRIVATE,
        .kind = VM_MAP_ENTRY_KIND_IMAGE,
    };
    h->maps.entries[1] = (struct vm_map_entry){
        .start = UINT64_C(0x5b412000),
        .end = UINT64_C(0x5b413000),
        .offset = 0U,
        .prot = VM_PROT_NONE,
        .flags = VM_MAP_PRIVATE | VM_MAP_ANONYMOUS,
        .kind = VM_MAP_ENTRY_KIND_GUARD,
    };
    h->maps.entries[2] = (struct vm_map_entry){
        .start = UINT64_C(0x5b413000),
        .end = UINT64_C(0x5b41b000),
        .offset = 0U,
        .prot = VM_PROT_READ | VM_PROT_WRITE,
        .flags = VM_MAP_PRIVATE | VM_MAP_ANONYMOUS,
        .kind = VM_MAP_ENTRY_KIND_ANON,
    };
    h->maps.entries[3] = (struct vm_map_entry){
        .start = UINT64_C(0x7ffff000),
        .end = UINT64_C(0x80000000),
        .offset = 0U,
        .prot = VM_PROT_READ | VM_PROT_WRITE,
        .flags = VM_MAP_PRIVATE,
        .kind = VM_MAP_ENTRY_KIND_STACK,
    };
    return true;
}

static bool add_grant(
    struct vfs_aslr_harness *h,
    endpoint_t ep,
    const void *data,
    size_t len,
    uint32_t perm,
    grant_t *out
)
{
    grant_t g = vfs_test_fixture_add_application_grant(
        &h->vfs.fixture, ep, perm, (const uint8_t *)data, len
    );

    CHECK(g != GRANT_NONE);
    *out = g;
    return true;
}

static bool dispatch_path(
    struct vfs_aslr_harness *h,
    endpoint_t ep,
    uint32_t msg_type,
    const char *path,
    uint32_t open_flags,
    uint32_t mode,
    struct vfs_result_action *act
)
{
    struct vfs_request req = vfs_core_test_request(&h->vfs, msg_type);
    grant_t g = GRANT_NONE;
    size_t plen = strlen(path) + 1U;

    CHECK(add_grant(h, ep, path, plen, GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.grant = g;
    req.path_length = (uint32_t)plen;
    req.open_flags = open_flags;
    req.mode = mode;
    CHECK(vfs_handle_request(&h->vfs.state, &req, &h->io, act) == VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
    return true;
}

static bool read_all_path(
    struct vfs_aslr_harness *h,
    endpoint_t ep,
    const char *path,
    char *out,
    size_t cap,
    size_t *len_out
)
{
    struct vfs_result_action act;
    uint32_t fd;
    size_t total = 0U;

    CHECK(dispatch_path(h, ep, VFS_MESSAGE_OPEN, path, VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK);
    fd = act.descriptor;
    for (;;) {
        uint8_t chunk[256] = {0};
        grant_t g = GRANT_NONE;
        struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_READ);

        CHECK(add_grant(h, ep, chunk, sizeof(chunk), GRANT_PERMISSION_WRITE, &g));
        req.source = ep;
        req.descriptor = fd;
        req.grant = g;
        req.count = sizeof(chunk);
        CHECK(vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == VFS_CORE_OK);
        CHECK(act.result == VFS_RESULT_OK);
        size_t n = (size_t)act.transferred_count;
        if (n > 0U) {
            uint8_t *gbytes = vfs_test_fixture_application_bytes(&h->vfs.fixture, g);
            CHECK(gbytes != NULL && total + n < cap);
            memcpy(out + total, gbytes, n);
            total += n;
        }
        CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));
        if (n == 0U) {
            break;
        }
    }
    out[total] = '\0';
    *len_out = total;

    struct vfs_request creq = vfs_core_test_request(&h->vfs, VFS_MESSAGE_CLOSE);
    creq.source = ep;
    creq.descriptor = fd;
    CHECK(vfs_handle_request(&h->vfs.state, &creq, &h->io, &act) == VFS_CORE_OK);
    CHECK(act.result == VFS_RESULT_OK);
    return true;
}

static bool write_aslr_path(
    struct vfs_aslr_harness *h,
    endpoint_t ep,
    const char *text,
    enum vfs_result *write_res_out
)
{
    struct vfs_result_action act;
    uint32_t fd;
    grant_t g = GRANT_NONE;
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_WRITE);

    CHECK(dispatch_path(
        h, ep, VFS_MESSAGE_OPEN, "/proc/sys/kernel/randomize_va_space",
        VFS_OPEN_WRITE | VFS_OPEN_TRUNC, 0U, &act
    ));
    if (act.result != VFS_RESULT_OK) {
        *write_res_out = act.result;
        return true;
    }
    fd = act.descriptor;
    CHECK(add_grant(h, ep, text, strlen(text), GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)strlen(text);
    CHECK(vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == VFS_CORE_OK);
    *write_res_out = act.result;
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    struct vfs_request creq = vfs_core_test_request(&h->vfs, VFS_MESSAGE_CLOSE);
    creq.source = ep;
    creq.descriptor = fd;
    CHECK(vfs_handle_request(&h->vfs.state, &creq, &h->io, &act) == VFS_CORE_OK);
    return true;
}

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void put_u64(uint8_t *p, uint64_t v)
{
    put_u32(p, (uint32_t)v);
    put_u32(p + 4, (uint32_t)(v >> 32));
}

static size_t build_pie_elf(
    uint8_t *buf,
    size_t cap,
    uint16_t e_type,
    uint64_t e_entry,
    const char *interp,
    bool duplicate_interp
)
{
    uint16_t phnum = duplicate_interp ? 2U : (interp != NULL ? 1U : 0U);
    size_t interp_off = 64U + (size_t)phnum * 56U;
    size_t interp_sz = interp != NULL ? (strlen(interp) + 1U) : 0U;
    size_t total = interp_off + interp_sz;

    if (total > cap) {
        return 0U;
    }
    memset(buf, 0, total);
    buf[0] = 0x7fU; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = 2U; buf[5] = 1U; buf[6] = 1U;
    put_u16(buf + 16U, e_type);
    put_u16(buf + 18U, 243U);
    put_u32(buf + 20U, 1U);
    put_u64(buf + 24U, e_entry);
    put_u64(buf + 32U, 64U);
    put_u16(buf + 52U, 64U);
    put_u16(buf + 54U, 56U);
    put_u16(buf + 56U, phnum);
    for (uint16_t i = 0; i < phnum; ++i) {
        uint8_t *ph = buf + 64U + (size_t)i * 56U;
        put_u32(ph + 0U, 3U); /* PT_INTERP */
        put_u32(ph + 4U, 4U); /* PF_R */
        put_u64(ph + 8U, interp_off);
        put_u64(ph + 16U, interp_off);
        put_u64(ph + 24U, interp_off);
        put_u64(ph + 32U, interp_sz);
        put_u64(ph + 40U, interp_sz);
        put_u64(ph + 48U, 1U);
    }
    if (interp != NULL) {
        memcpy(buf + interp_off, interp, interp_sz);
    }
    return total;
}

static bool test_elf_interp_parser_and_rewriter(void)
{
    uint8_t elf[512];
    char interp[VFS_ELF_INTERP_PATH_MAX];
    size_t sz;

    /* Valid PIE ET_DYN with PT_INTERP */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0x1d8U, "/lib/ld.so", false);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_OK);
    CHECK(strcmp(interp, "/lib/ld.so") == 0);

    /* ET_EXEC returns NONE */
    sz = build_pie_elf(elf, sizeof(elf), 2U, 0x40000000U, "/lib/ld.so", false);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_NONE);

    /* ET_DYN with e_entry == 0 (shared library with accidental PT_INTERP) -> INVALID */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0U, "/lib/ld.so", false);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_INVALID);

    /* Relative PT_INTERP -> INVALID */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0x1d8U, "lib/ld.so", false);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_INVALID);

    /* Duplicate PT_INTERP -> INVALID */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0x1d8U, "/lib/ld.so", true);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_INVALID);

    /* Embedded NUL inside PT_INTERP -> INVALID */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0x1d8U, "/lib/ld.so", false);
    elf[64U + 56U + 4U] = '\0';
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_INVALID);

    /* ADR-0259: RV64IMAC LP64 soft-float ABI enforcement in PT_INTERP parser.
     * e_flags == 0 and EF_RISCV_RVC (0x1) succeed; EF_RISCV_FLOAT_ABI_* (0x2/0x4/0x6) & RVE (0x8) fail. */
    sz = build_pie_elf(elf, sizeof(elf), 3U, 0x1d8U, "/lib/ld.so", false);
    put_u32(elf + 48U, 0x1U);
    CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_OK);
    {
        static const uint32_t bad_flags[5] = {0x2U, 0x3U, 0x4U, 0x6U, 0x8U};
        for (size_t i = 0U; i < 5U; ++i) {
            put_u32(elf + 48U, bad_flags[i]);
            CHECK(vfs_elf_parse_interp(elf, sz, interp, sizeof(interp)) == VFS_ELF_INTERP_INVALID);
        }
    }

    /* Test request rewriting: preserves descriptor_actions, strips LD_* in secure mode. */
    uint8_t orig_req[SPAWN_REQUEST_SIZE_MAX];
    uint8_t new_req[SPAWN_REQUEST_SIZE_MAX];
    const char *argv[] = {"custom_name", "arg1"};
    const char *envp[] = {"HOME=/root", "LD_LIBRARY_PATH=/tmp/evil", "LD_PRELOAD=/tmp/x.so", "PATH=/bin"};
    struct spawn_descriptor_action da[1] = {{.source = 3, .destination = 1, .operation = SPAWN_DESCRIPTOR_DUPLICATE}};
    size_t orig_sz = 0U;
    struct spawn_request dec = {0};
    struct spawn_request re_dec = {0};
    uint32_t new_sz = 0U;
    uint64_t new_sp = 0U;

    CHECK(spawn_request_build(
        orig_req, sizeof(orig_req), "/persist/dynapp", argv, 2U, envp, 4U, da, 1U, &orig_sz
    ) == SPAWN_REQUEST_BUILD_OK);
    CHECK(spawn_request_decode(orig_req, orig_sz, &dec) == SPAWN_REQUEST_OK);

    /* Non-secure mode keeps LD_LIBRARY_PATH and uses --exec */
    CHECK(vfs_elf_rewrite_interp_request(
        orig_req, &dec, "/lib/ld.so", false, 0U, false,
        new_req, sizeof(new_req), &new_sz, &new_sp
    ) == VFS_CONTROL_RESULT_OK);
    CHECK(spawn_request_decode(new_req, new_sz, &re_dec) == SPAWN_REQUEST_OK);
    CHECK(re_dec.argument_count == 6U);
    CHECK(re_dec.environment_count == 4U);
    CHECK(re_dec.descriptor_action_count == 1U);
    CHECK(strcmp((const char *)&new_req[re_dec.path.offset], "/lib/ld.so") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[1].offset], "--exec") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[2].offset], "/persist/dynapp") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[3].offset], "--") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[4].offset], "custom_name") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[5].offset], "arg1") == 0);
    CHECK((new_sp & 15U) == 0U && new_sp < SPAWN_APP_STACK_TOP);

    /* Secure mode strips LD_LIBRARY_PATH + LD_PRELOAD and passes --exec-secure */
    CHECK(vfs_elf_rewrite_interp_request(
        orig_req, &dec, "/lib/ld.so", false, 0U, true,
        new_req, sizeof(new_req), &new_sz, &new_sp
    ) == VFS_CONTROL_RESULT_OK);
    CHECK(spawn_request_decode(new_req, new_sz, &re_dec) == SPAWN_REQUEST_OK);
    CHECK(re_dec.environment_count == 2U);
    CHECK(strcmp((const char *)&new_req[re_dec.arguments[1].offset], "--exec-secure") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.environment[0].offset], "HOME=/root") == 0);
    CHECK(strcmp((const char *)&new_req[re_dec.environment[1].offset], "PATH=/bin") == 0);

    return true;
}

static bool test_proc_maps_and_aslr_sysctl(void)
{
    static struct vfs_aslr_harness h;
    struct vfs_result_action act;
    char buf[2048];
    size_t len = 0U;
    enum vfs_result wres = VFS_RESULT_OK;
    endpoint_t ep;
    size_t pslot = 0U;

    CHECK(init_harness(&h));
    ep = h.vfs.application_endpoint;
    CHECK(vfs_find_process(&h.vfs.state, ep, &pslot));

    /* Root reads /proc/self/maps and sees image, guard, anon, stack */
    CHECK(read_all_path(&h, ep, "/proc/self/maps", buf, sizeof(buf), &len));
    CHECK(strstr(buf, "40000000-40005000 r-xp") != NULL);
    CHECK(strstr(buf, "[image]") != NULL);
    CHECK(strstr(buf, "5b412000-5b413000 ---p") != NULL);
    CHECK(strstr(buf, "[guard]") != NULL);
    CHECK(strstr(buf, "5b413000-5b41b000 rw-p") != NULL);
    CHECK(strstr(buf, "[anon]") != NULL);
    CHECK(strstr(buf, "7ffff000-80000000 rw-p") != NULL);
    CHECK(strstr(buf, "[stack]") != NULL);

    /* stat("/proc/self/maps") reports mode 0400 and size 0 (non-leaking) */
    CHECK(dispatch_path(&h, ep, VFS_MESSAGE_STAT, "/proc/self/maps", 0U, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK);
    CHECK((act.mode & 0777U) == 0400U);
    CHECK(act.transferred_count == 0U);

    /* /proc/sys/kernel/randomize_va_space read & write by root */
    CHECK(read_all_path(&h, ep, "/proc/sys/kernel/randomize_va_space", buf, sizeof(buf), &len));
    CHECK(strcmp(buf, "2\n") == 0);

    CHECK(write_aslr_path(&h, ep, "0\n", &wres) && wres == VFS_RESULT_OK);
    CHECK(read_all_path(&h, ep, "/proc/sys/kernel/randomize_va_space", buf, sizeof(buf), &len));
    CHECK(strcmp(buf, "0\n") == 0);

    CHECK(write_aslr_path(&h, ep, "3\n", &wres) && wres == VFS_RESULT_MALFORMED);
    CHECK(write_aslr_path(&h, ep, "abc\n", &wres) && wres == VFS_RESULT_MALFORMED);
    CHECK(write_aslr_path(&h, ep, "2\n", &wres) && wres == VFS_RESULT_OK);
    CHECK(h.aslr_mode == 2U);

    /* Attach a second unprivileged process (alice, pid 20) via canonical attach_console */
    endpoint_t user_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 12U);
    enum vfs_trusted_result trusted = VFS_TRUSTED_NO_SPACE;
    size_t user_slot = 0U;

    CHECK(vfs_attach_console(&h.vfs.state, user_ep, 0, &trusted) == VFS_CORE_OK
          && trusted == VFS_TRUSTED_OK);
    CHECK(vfs_find_process(&h.vfs.state, user_ep, &user_slot));
    h.vfs.state.processes[user_slot].semantic_pid = 20U;
    h.vfs.state.processes[user_slot].ruid = 1000U;
    h.vfs.state.processes[user_slot].euid = 1000U;

    /* Non-root alice can read randomize_va_space, cannot write it */
    CHECK(read_all_path(&h, user_ep, "/proc/sys/kernel/randomize_va_space", buf, sizeof(buf), &len));
    CHECK(strcmp(buf, "2\n") == 0);
    CHECK(write_aslr_path(&h, user_ep, "0\n", &wres) && wres == VFS_RESULT_ACCESS);

    /* Alice can read own /proc/self/maps, gets EACCES on root's /proc/42/maps */
    CHECK(read_all_path(&h, user_ep, "/proc/self/maps", buf, sizeof(buf), &len));
    CHECK(strstr(buf, "[stack]") != NULL);

    CHECK(dispatch_path(&h, user_ep, VFS_MESSAGE_OPEN, "/proc/42/maps", VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_ACCESS);
    CHECK(dispatch_path(&h, user_ep, VFS_MESSAGE_ACCESS, "/proc/42/maps", 0U, VFS_R_OK, &act));
    CHECK(act.result == VFS_RESULT_ACCESS);

    /* Root CAN read alice's /proc/20/maps */
    CHECK(read_all_path(&h, ep, "/proc/20/maps", buf, sizeof(buf), &len));
    CHECK(strstr(buf, "[image]") != NULL);

    /* CVE-2012-0056 regression: pre-open /proc/<child>/maps as alice, then elevate child
     * to setuid-root (euid=0) or setgid (rgid!=egid); read() MUST return EACCES and
     * lseek(SEEK_END) MUST return 0 without leaking live map length! */
    endpoint_t child_ep = (endpoint_t)((UINT32_C(1) << ENDPOINT_SLOT_BITS) | 13U);
    size_t child_slot = 0U;
    uint32_t held_fd = 0U;

    CHECK(vfs_attach_console(&h.vfs.state, child_ep, 0, &trusted) == VFS_CORE_OK
          && trusted == VFS_TRUSTED_OK);
    CHECK(vfs_find_process(&h.vfs.state, child_ep, &child_slot));
    h.vfs.state.processes[child_slot].semantic_pid = 21U;
    h.vfs.state.processes[child_slot].ruid = 1000U;
    h.vfs.state.processes[child_slot].euid = 1000U;
    h.vfs.state.processes[child_slot].rgid = 1000U;
    h.vfs.state.processes[child_slot].egid = 1000U;

    CHECK(dispatch_path(&h, user_ep, VFS_MESSAGE_OPEN, "/proc/21/maps", VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK);
    held_fd = act.descriptor;

    /* Elevate child to setuid-root (same endpoint across transactional exec) */
    h.vfs.state.processes[child_slot].euid = 0U;
    {
        uint8_t sink[128];
        grant_t rg = GRANT_NONE;
        struct vfs_request rreq = vfs_core_test_request(&h.vfs, VFS_MESSAGE_READ);
        struct vfs_request sreq = vfs_core_test_request(&h.vfs, VFS_MESSAGE_LSEEK);

        CHECK(add_grant(&h, user_ep, sink, sizeof(sink), GRANT_PERMISSION_WRITE, &rg));
        rreq.source = user_ep;
        rreq.descriptor = held_fd;
        rreq.grant = rg;
        rreq.count = sizeof(sink);
        CHECK(vfs_handle_request(&h.vfs.state, &rreq, &h.io, &act) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, rg));
        CHECK(act.result == VFS_RESULT_ACCESS);

        sreq.source = user_ep;
        sreq.descriptor = held_fd;
        sreq.command = VFS_SEEK_END;
        sreq.seek_offset = 0;
        CHECK(vfs_handle_request(&h.vfs.state, &sreq, &h.io, &act) == VFS_CORE_OK);
        CHECK(act.result == VFS_RESULT_OK && act.position == 0U);
    }

    /* Setgid-elevated child (euid==1000, rgid!=egid) is also blocked for non-root alice */
    h.vfs.state.processes[child_slot].euid = 1000U;
    h.vfs.state.processes[child_slot].egid = 42U;
    CHECK(dispatch_path(&h, user_ep, VFS_MESSAGE_OPEN, "/proc/21/maps", VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_ACCESS);
    CHECK(dispatch_path(&h, user_ep, VFS_MESSAGE_ACCESS, "/proc/21/maps", 0U, VFS_R_OK, &act));
    CHECK(act.result == VFS_RESULT_ACCESS);
    {
        uint8_t sink[128];
        grant_t rg = GRANT_NONE;
        struct vfs_request rreq = vfs_core_test_request(&h.vfs, VFS_MESSAGE_READ);

        CHECK(add_grant(&h, user_ep, sink, sizeof(sink), GRANT_PERMISSION_WRITE, &rg));
        rreq.source = user_ep;
        rreq.descriptor = held_fd;
        rreq.grant = rg;
        rreq.count = sizeof(sink);
        CHECK(vfs_handle_request(&h.vfs.state, &rreq, &h.io, &act) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, rg));
        CHECK(act.result == VFS_RESULT_ACCESS);
    }
    /* Root can still read setgid child's maps */
    CHECK(read_all_path(&h, ep, "/proc/21/maps", buf, sizeof(buf), &len));
    CHECK(strstr(buf, "[image]") != NULL);
    {
        struct vfs_request creq = vfs_core_test_request(&h.vfs, VFS_MESSAGE_CLOSE);
        creq.source = user_ep;
        creq.descriptor = held_fd;
        CHECK(vfs_handle_request(&h.vfs.state, &creq, &h.io, &act) == VFS_CORE_OK);
        CHECK(act.result == VFS_RESULT_OK);
    }
    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

    return true;
}

static bool write_ramfs_file(
    struct vfs_aslr_harness *h,
    endpoint_t ep,
    const char *path,
    const uint8_t *data,
    size_t len,
    uint32_t mode
)
{
    struct vfs_result_action act;
    uint32_t fd;
    grant_t g = GRANT_NONE;
    struct vfs_request req = vfs_core_test_request(&h->vfs, VFS_MESSAGE_WRITE);

    CHECK(dispatch_path(
        h, ep, VFS_MESSAGE_OPEN, path,
        VFS_OPEN_WRITE | VFS_OPEN_CREATE | VFS_OPEN_TRUNC, mode, &act
    ));
    CHECK(act.result == VFS_RESULT_OK);
    fd = act.descriptor;
    CHECK(add_grant(h, ep, data, len, GRANT_PERMISSION_READ, &g));
    req.source = ep;
    req.descriptor = fd;
    req.grant = g;
    req.count = (uint32_t)len;
    CHECK(vfs_handle_request(&h->vfs.state, &req, &h->io, &act) == VFS_CORE_OK);
    CHECK(act.result == VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h->vfs.fixture, g));

    struct vfs_request creq = vfs_core_test_request(&h->vfs, VFS_MESSAGE_CLOSE);
    creq.source = ep;
    creq.descriptor = fd;
    CHECK(vfs_handle_request(&h->vfs.state, &creq, &h->io, &act) == VFS_CORE_OK);
    CHECK(act.result == VFS_RESULT_OK);

    CHECK(dispatch_path(h, ep, VFS_MESSAGE_CHMOD, path, 0U, mode, &act));
    CHECK(act.result == VFS_RESULT_OK);
    return true;
}

static bool test_vfs_spawn_prepare_image_pt_interp(void)
{
    static struct vfs_aslr_harness h;
    struct vfs_result_action act;
    struct vfs_control_result_action cact;
    uint8_t interp_elf[512];
    uint8_t pie_elf[512];
    uint8_t rec_elf[512];
    uint8_t spawn_req[SPAWN_REQUEST_SIZE_MAX];
    size_t interp_sz;
    size_t pie_sz;
    size_t rec_sz;
    size_t spawn_sz = 0U;
    endpoint_t ep;
    grant_t req_grant = GRANT_NONE;

    CHECK(init_harness(&h));
    ep = h.vfs.application_endpoint;

    /* Create /lib/ld.so (ET_EXEC), /pie_app (ET_DYN + PT_INTERP=/lib/ld.so), /rec_app (recursive interp) */
    CHECK(dispatch_path(&h, ep, VFS_MESSAGE_MKDIR, "/lib", 0U, 0755U, &act));
    CHECK(act.result == VFS_RESULT_OK);

    interp_sz = build_pie_elf(interp_elf, sizeof(interp_elf), 2U, 0x40000000U, NULL, false);
    pie_sz = build_pie_elf(pie_elf, sizeof(pie_elf), 3U, 0x1d8U, "/lib/ld.so", false);
    rec_sz = build_pie_elf(rec_elf, sizeof(rec_elf), 3U, 0x1d8U, "/pie_app", false);
    CHECK(interp_sz > 0U && pie_sz > 0U && rec_sz > 0U);

    CHECK(write_ramfs_file(&h, ep, "/lib/ld.so", interp_elf, interp_sz, 0755U));
    CHECK(write_ramfs_file(&h, ep, "/pie_app", pie_elf, pie_sz, 04755U));
    CHECK(write_ramfs_file(&h, ep, "/rec_app", rec_elf, rec_sz, 0755U));

    /* 1. PREPARE_IMAGE on setuid /pie_app rewrites to /lib/ld.so --exec-secure and strips LD_LIBRARY_PATH! */
    const char *argv[] = {"pie_app", "hello"};
    const char *envp[] = {"PATH=/bin", "LD_LIBRARY_PATH=/tmp/evil"};
    CHECK(spawn_request_build(
        spawn_req, sizeof(spawn_req), "/pie_app", argv, 2U, envp, 2U, NULL, 0U, &spawn_sz
    ) == SPAWN_REQUEST_BUILD_OK);
    CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));

    struct vfs_control_request creq = {
        .version = VFS_PROTOCOL_VERSION,
        .command = VFS_CONTROL_PREPARE_IMAGE,
        .source = h.vfs.state.pm_endpoint,
        .reply_token = 100U,
        .lifecycle_token = 1U,
        .semantic_pid = 77U,
        .parent_endpoint = ep,
        .request_grant = req_grant,
        .request_size = (uint32_t)spawn_sz,
    };
    CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
    CHECK(cact.result == VFS_CONTROL_RESULT_OK);
    CHECK(cact.rewritten_stack != 0U && (cact.rewritten_stack & 15U) == 0U);
    CHECK(cact.executable_size == interp_sz);

    struct spawn_request rewritten = {0};
    CHECK(spawn_request_decode(h.vfs.state.spawn_request_bytes, cact.request_size, &rewritten)
          == SPAWN_REQUEST_OK);
    CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.path.offset], "/lib/ld.so") == 0);
    CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.arguments[1].offset], "--exec-secure") == 0);
    CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.arguments[2].offset], "/pie_app") == 0);
    CHECK(rewritten.environment_count == 1U);
    CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.environment[0].offset], "PATH=/bin") == 0);

    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

    /* Release the prepared transaction cleanly so VFS returns to IDLE with balanced vnode refcounts! */
    struct vfs_control_request abreq = {
        .version = VFS_PROTOCOL_VERSION,
        .command = VFS_CONTROL_RELEASE_IMAGE,
        .source = h.vfs.state.pm_endpoint,
        .reply_token = 101U,
        .lifecycle_token = 1U,
        .image_token = cact.image_token,
    };
    CHECK(vfs_handle_control(&h.vfs.state, &abreq, &h.io, &cact) == VFS_CORE_OK);
    CHECK(cact.result == VFS_CONTROL_RESULT_OK);
    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

    /* 2. Recursive PT_INTERP (/rec_app -> /pie_app -> /lib/ld.so) MUST be rejected with EXECUTABLE! */
    const char *rargv[] = {"rec_app"};
    CHECK(spawn_request_build(
        spawn_req, sizeof(spawn_req), "/rec_app", rargv, 1U, NULL, 0U, NULL, 0U, &spawn_sz
    ) == SPAWN_REQUEST_BUILD_OK);
    CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
    creq.reply_token = 102U;
    creq.lifecycle_token = 2U;
    creq.request_grant = req_grant;
    creq.request_size = (uint32_t)spawn_sz;
    CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
    CHECK(cact.result == VFS_CONTROL_RESULT_EXECUTABLE);
    CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

    /* 3. fexecve (by_fd) on non-O_CLOEXEC setuid PIE descriptor rewrites to --exec-fd-secure */
    CHECK(dispatch_path(&h, ep, VFS_MESSAGE_OPEN, "/pie_app", VFS_OPEN_READ, 0U, &act));
    CHECK(act.result == VFS_RESULT_OK);
    uint32_t exec_fd = act.descriptor;
    {
        char fd_path[32];
        snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%u", exec_fd);
        CHECK(spawn_request_build(
            spawn_req, sizeof(spawn_req), fd_path, argv, 2U, envp, 2U, NULL, 0U, &spawn_sz
        ) == SPAWN_REQUEST_BUILD_OK);
        CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
        creq.reply_token = 103U;
        creq.lifecycle_token = 3U;
        creq.request_grant = req_grant;
        creq.request_size = (uint32_t)spawn_sz;
        creq.extra = VFS_PREPARE_IMAGE_BY_FD | (uint64_t)exec_fd;
        CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(spawn_request_decode(h.vfs.state.spawn_request_bytes, cact.request_size, &rewritten)
              == SPAWN_REQUEST_OK);
        CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.arguments[1].offset],
                     "--exec-fd-secure") == 0);
        CHECK(rewritten.environment_count == 1U);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

        abreq.reply_token = 104U;
        abreq.lifecycle_token = 3U;
        abreq.image_token = cact.image_token;
        CHECK(vfs_handle_control(&h.vfs.state, &abreq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    }
    {
        struct vfs_request close_req = vfs_core_test_request(&h.vfs, VFS_MESSAGE_CLOSE);
        close_req.source = ep;
        close_req.descriptor = exec_fd;
        CHECK(vfs_handle_request(&h.vfs.state, &close_req, &h.io, &act) == VFS_CORE_OK);
        CHECK(act.result == VFS_RESULT_OK);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    }

    /*
     * 4. Oversized (> SPAWN_APP_EXECUTABLE_SIZE_MAX) PT_INTERP PIE (e.g., self-hosted
     *    /persist/c17_s2) probes only the leading 4 KiB header page and delegates loading to
     *    /lib/ld.so without growing VFS's static executable buffer; oversized static ET_EXEC
     *    without PT_INTERP still returns MICROS_VFS_CONTROL_RESULT_TOO_BIG.
     */
    {
        size_t big_sz = SPAWN_APP_EXECUTABLE_SIZE_MAX + 1U;
        uint8_t *big_buf = (uint8_t *)calloc(1U, big_sz);
        const char *bargv[] = {"big_pie", "--version"};

        CHECK(big_buf != NULL);
        CHECK(build_pie_elf(big_buf, 512U, 3U, 0x1d8U, "/lib/ld.so", false) > 0U);
        h.vfs.state.mfs_root = true;
        CHECK(vfs_test_fixture_add_root_file_with_mode(
            &h.vfs.fixture, "big_pie", RAMFS_MODE_REGULAR | UINT32_C(0755),
            big_buf, big_sz
        ));
        CHECK(spawn_request_build(
            spawn_req, sizeof(spawn_req), "/big_pie", bargv, 2U, NULL, 0U, NULL, 0U, &spawn_sz
        ) == SPAWN_REQUEST_BUILD_OK);
        CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
        creq.reply_token = 105U;
        creq.lifecycle_token = 4U;
        creq.extra = 0U;
        creq.request_grant = req_grant;
        creq.request_size = (uint32_t)spawn_sz;
        CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(cact.executable_size == interp_sz);
        CHECK(spawn_request_decode(h.vfs.state.spawn_request_bytes, cact.request_size, &rewritten)
              == SPAWN_REQUEST_OK);
        CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.path.offset], "/lib/ld.so") == 0);
        CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.arguments[2].offset], "/big_pie") == 0);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

        abreq.reply_token = 106U;
        abreq.lifecycle_token = 4U;
        abreq.image_token = cact.image_token;
        CHECK(vfs_handle_control(&h.vfs.state, &abreq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

        /* Oversized ET_EXEC without PT_INTERP must still fail with TOO_BIG and zeroed state. */
        memset(big_buf, 0, 512U);
        CHECK(build_pie_elf(big_buf, 512U, 2U, 0x40000000U, NULL, false) > 0U);
        CHECK(vfs_test_fixture_add_root_file_with_mode(
            &h.vfs.fixture, "big_static", RAMFS_MODE_REGULAR | UINT32_C(0755),
            big_buf, big_sz
        ));
        CHECK(spawn_request_build(
            spawn_req, sizeof(spawn_req), "/big_static", bargv, 1U, NULL, 0U, NULL, 0U, &spawn_sz
        ) == SPAWN_REQUEST_BUILD_OK);
        CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
        creq.reply_token = 107U;
        creq.lifecycle_token = 5U;
        creq.request_grant = req_grant;
        creq.request_size = (uint32_t)spawn_sz;
        CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
        CHECK(cact.result == VFS_CONTROL_RESULT_TOO_BIG);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
        free(big_buf);
    }

    /*
     * 5. Sandboxed caller security:
     *    - Custom non-/lib/ld.so PT_INTERP MUST be rejected with ACCESS (cannot arm LDSO_BOOTSTRAP).
     *    - Trusted /lib/ld.so under sandbox MUST force --exec-secure and strip LD_LIBRARY_PATH.
     */
    {
        size_t caller_slot = 0U;
        uint8_t evil_interp_elf[256];
        uint8_t evil_pie_elf[512];
        size_t evil_interp_sz = build_pie_elf(
            evil_interp_elf, sizeof(evil_interp_elf), 2U, 0x40000000U, NULL, false
        );
        size_t evil_pie_sz = build_pie_elf(
            evil_pie_elf, sizeof(evil_pie_elf), 3U, 0x1d8U, "/evil_interp", false
        );
        const char *sargv[] = {"pie_sb"};
        const char *senvp[] = {"HOME=/", "LD_LIBRARY_PATH=/tmp/evil"};

        CHECK(vfs_find_process(&h.vfs.state, ep, &caller_slot));
        CHECK(evil_interp_sz > 0U && evil_pie_sz > 0U);
        CHECK(vfs_test_fixture_add_root_file_with_mode(
            &h.vfs.fixture, "evil_interp", RAMFS_MODE_REGULAR | UINT32_C(0755),
            evil_interp_elf, evil_interp_sz
        ));
        CHECK(vfs_test_fixture_add_root_file_with_mode(
            &h.vfs.fixture, "evil_pie", RAMFS_MODE_REGULAR | UINT32_C(0755),
            evil_pie_elf, evil_pie_sz
        ));

        /* Arm pledge on caller (non-setuid normal PIE). */
        h.vfs.state.sandbox[caller_slot].flags =
            SANDBOX_FLAG_PLEDGE_ACTIVE | SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE;
        h.vfs.state.sandbox[caller_slot].promises =
            SANDBOX_PLEDGE_STDIO | SANDBOX_PLEDGE_EXEC | SANDBOX_PLEDGE_RPATH;
        h.vfs.state.sandbox[caller_slot].exec_promises = SANDBOX_PLEDGE_STDIO;

        /* Custom PT_INTERP -> ACCESS */
        CHECK(spawn_request_build(
            spawn_req, sizeof(spawn_req), "/evil_pie", sargv, 1U, senvp, 2U, NULL, 0U, &spawn_sz
        ) == SPAWN_REQUEST_BUILD_OK);
        CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
        creq.reply_token = 108U;
        creq.lifecycle_token = 6U;
        creq.extra = 0U;
        creq.request_grant = req_grant;
        creq.request_size = (uint32_t)spawn_sz;
        CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
        CHECK(cact.result == VFS_CONTROL_RESULT_ACCESS);
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);

        /* Non-setuid PIE with trusted /lib/ld.so under sandbox -> --exec-secure & LD_LIBRARY_PATH stripped */
        CHECK(spawn_request_build(
            spawn_req, sizeof(spawn_req), "/big_pie", sargv, 1U, senvp, 2U, NULL, 0U, &spawn_sz
        ) == SPAWN_REQUEST_BUILD_OK);
        CHECK(add_grant(&h, h.vfs.state.pm_endpoint, spawn_req, spawn_sz, GRANT_PERMISSION_READ, &req_grant));
        creq.reply_token = 109U;
        creq.lifecycle_token = 7U;
        creq.extra = 0U;
        creq.request_grant = req_grant;
        creq.request_size = (uint32_t)spawn_sz;
        CHECK(vfs_handle_control(&h.vfs.state, &creq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&h.vfs.fixture, req_grant));
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        CHECK(spawn_request_decode(h.vfs.state.spawn_request_bytes, cact.request_size, &rewritten)
              == SPAWN_REQUEST_OK);
        CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.arguments[1].offset],
                     "--exec-secure") == 0);
        CHECK(rewritten.environment_count == 1U);
        CHECK(strcmp((const char *)&h.vfs.state.spawn_request_bytes[rewritten.environment[0].offset],
                     "HOME=/") == 0);

        abreq.reply_token = 110U;
        abreq.lifecycle_token = 7U;
        abreq.image_token = cact.image_token;
        CHECK(vfs_handle_control(&h.vfs.state, &abreq, &h.io, &cact) == VFS_CORE_OK);
        CHECK(cact.result == VFS_CONTROL_RESULT_OK);
        h.vfs.state.sandbox[caller_slot].flags = 0U;
        CHECK(vfs_state_validate(&h.vfs.state) == VFS_CORE_OK);
    }

    return true;
}

int main(void)
{
    if (!test_elf_interp_parser_and_rewriter()
        || !test_proc_maps_and_aslr_sysctl()
        || !test_vfs_spawn_prepare_image_pt_interp()) {
        return 1;
    }
    printf("vfs_aslr_interp_test: PASS\n");
    return 0;
}
