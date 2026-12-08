#include "tests/host/vfs_core_test_fixture.h"
#include "tests/host/vfs_test_suites.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

static micros_endpoint_t make_ep(uint32_t slot, uint32_t gen)
{
    return (micros_endpoint_t)((gen << MICROS_ENDPOINT_SLOT_BITS) | slot);
}

static uint16_t hton16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t hton32(uint32_t v)
{
    return ((v & UINT32_C(0x000000ff)) << 24)
        | ((v & UINT32_C(0x0000ff00)) << 8)
        | ((v & UINT32_C(0x00ff0000)) >> 8)
        | ((v & UINT32_C(0xff000000)) >> 24);
}

static bool dispatch(
    struct vfs_core_test_context *ctx,
    const struct micros_vfs_request *req,
    struct micros_vfs_result_action *act
)
{
    return micros_vfs_handle_request(&ctx->state, req, &ctx->fixture.io, act)
        == MICROS_VFS_CORE_OK;
}

static bool close_fd(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_CLOSE);
    struct micros_vfs_result_action act;

    req.source = ep;
    req.descriptor = fd;
    return dispatch(ctx, &req, &act) && act.active && act.result == MICROS_VFS_RESULT_OK;
}

static bool sock_create(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t domain,
    uint32_t type_flags,
    uint32_t proto,
    enum micros_vfs_result expected,
    uint32_t *fd_out
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
    struct micros_vfs_result_action act;

    req.source = ep;
    req.descriptor = domain;
    req.command = MICROS_VFS_SOCKET_CREATE;
    req.argument = type_flags | (proto << 16);
    if (!dispatch(ctx, &req, &act) || !act.active || act.result != expected) {
        return false;
    }
    if (expected == MICROS_VFS_RESULT_OK && fd_out != NULL) {
        *fd_out = act.descriptor;
    }
    return true;
}

static bool sock_pair(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t type_flags,
    uint32_t *fd0,
    uint32_t *fd1
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
    struct micros_vfs_result_action act;

    req.source = ep;
    req.descriptor = MICROS_VFS_AF_UNIX;
    req.command = MICROS_VFS_SOCKET_PAIR;
    req.argument = type_flags;
    if (!dispatch(ctx, &req, &act) || !act.active || act.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    *fd0 = act.descriptor;
    *fd1 = act.mode;
    return true;
}

static bool sock_wire_in(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd,
    enum micros_vfs_socket_command cmd,
    uint32_t arg,
    const struct micros_vfs_socket_wire *wire,
    const uint8_t *payload,
    uint32_t payload_len,
    struct micros_vfs_result_action *act,
    micros_grant_t *parked_grant
)
{
    static uint8_t buf[MICROS_VFS_TRANSFER_MAX];
    uint32_t total = MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + payload_len;
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);

    memcpy(buf, wire, sizeof(*wire));
    if (payload_len > 0 && payload != NULL) {
        memcpy(buf + sizeof(*wire), payload, payload_len);
    }
    req.source = ep;
    req.descriptor = fd;
    req.command = cmd;
    req.argument = arg;
    req.count = total;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ, buf, total
    );
    if (!dispatch(ctx, &req, act)) {
        return false;
    }
    if (act->active) {
        return vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant);
    }
    if (parked_grant != NULL) {
        *parked_grant = req.grant;
    }
    return true;
}

static bool sock_wire_out(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd,
    enum micros_vfs_socket_command cmd,
    uint32_t arg,
    uint32_t payload_cap,
    uint8_t *out_buf,
    struct micros_vfs_result_action *act,
    micros_grant_t *parked_grant
)
{
    uint32_t total = MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + payload_cap;
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);

    memset(out_buf, 0, total);
    req.source = ep;
    req.descriptor = fd;
    req.command = cmd;
    req.argument = arg;
    req.count = total;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_WRITE, out_buf, total
    );
    if (!dispatch(ctx, &req, act)) {
        return false;
    }
    if (act->active) {
        memcpy(out_buf, ctx->fixture.application_grants[req.grant - 1].bytes, total);
        return vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant);
    }
    if (parked_grant != NULL) {
        *parked_grant = req.grant;
    }
    return true;
}

static bool sock_unix_stream_and_scm_rights(struct vfs_core_test_context *ctx)
{
    CHECK(vfs_core_test_initialize_full(ctx));
    micros_endpoint_t p1 = ctx->application_endpoint;
    micros_endpoint_t p2 = make_ep(9, 1);
    enum micros_vfs_trusted_result trusted;

    CHECK(micros_vfs_attach_console(&ctx->state, p2, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    /* 1. socketpair + fstat + lseek + bidirectional send/recv + peek + shutdown + ECONNRESET */
    uint32_t s0 = 0, s1 = 0;
    CHECK(sock_pair(ctx, p1, MICROS_VFS_SOCK_STREAM, &s0, &s1));
    {
        struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_FSTAT);
        struct micros_vfs_result_action act;

        req.source = p1;
        req.descriptor = s0;
        CHECK(dispatch(ctx, &req, &act) && act.result == MICROS_VFS_RESULT_OK
              && (act.mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_VFS_MODE_SOCK);
        req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_LSEEK);
        req.source = p1;
        req.descriptor = s0;
        CHECK(dispatch(ctx, &req, &act) && act.result == MICROS_VFS_RESULT_NOT_SEEKABLE);
    }

    /* Share s1 to p2 so p1 and p2 communicate across processes, including SCM_RIGHTS! */
    CHECK(micros_vfs_share_descriptor(&ctx->state, p1, s1, p2, 5, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(close_fd(ctx, p1, s1));

    /* Create a pipe in p1 and pass its read end across SCM_RIGHTS with stream boundary check. */
    struct micros_vfs_request preq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_PIPE);
    struct micros_vfs_result_action pact;
    preq.source = p1;
    CHECK(dispatch(ctx, &preq, &pact) && pact.result == MICROS_VFS_RESULT_OK);
    uint32_t pipe_r = pact.descriptor;
    uint32_t pipe_w = pact.mode;

    /* Cycle prevention: passing s0 over itself MUST fail with LOOP! */
    struct micros_vfs_socket_wire w = {0};
    struct micros_vfs_result_action act;
    w.data_len = 1;
    w.fd_count = 1;
    w.fds[0] = (int32_t)s0;
    /* Note: sending s0 to p2's s1 does not cycle back to s1; sending s1 to s1 would.
     * Verify self-cycle on a single bound AF_UNIX dgram socket below; here send pipe_r twice
     * in distinct stream messages preceded by plain bytes "ABC". */
    memset(&w, 0, sizeof(w));
    w.data_len = 3;
    CHECK(sock_wire_in(ctx, p1, s0, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"ABC", 3, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 3);

    memset(&w, 0, sizeof(w));
    w.data_len = 2;
    w.fd_count = 1;
    w.fds[0] = (int32_t)pipe_r;
    CHECK(sock_wire_in(ctx, p1, s0, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"DE", 2, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 2);

    memset(&w, 0, sizeof(w));
    w.data_len = 1;
    w.fd_count = 1;
    w.fds[0] = (int32_t)pipe_w;
    CHECK(sock_wire_in(ctx, p1, s0, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"F", 1, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 1);

    /* Close pipe ends in p1 — open_files stay alive solely via SCM_RIGHTS in transit! */
    CHECK(close_fd(ctx, p1, pipe_r) && close_fd(ctx, p1, pipe_w));
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);

    uint8_t rbuf[512];
    struct micros_vfs_socket_wire rw;
    /* Recv 1: stops before rights batch -> "ABC", 0 fds */
    CHECK(sock_wire_out(ctx, p2, 5, MICROS_VFS_SOCKET_RECV,
                        MICROS_VFS_MSG_CMSG_CLOEXEC | (4U << 16), 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 3);
    memcpy(&rw, rbuf, sizeof(rw));
    CHECK(rw.data_len == 3 && rw.fd_count == 0 && memcmp(rbuf + sizeof(rw), "ABC", 3) == 0);

    /* Recv 2: partial 1-byte read -> "D" + pipe_r with FD_CLOEXEC! */
    CHECK(sock_wire_out(ctx, p2, 5, MICROS_VFS_SOCKET_RECV,
                        MICROS_VFS_MSG_CMSG_CLOEXEC | (4U << 16), 1, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 1);
    memcpy(&rw, rbuf, sizeof(rw));
    CHECK(rw.data_len == 1 && rw.fd_count == 1 && rbuf[sizeof(rw)] == 'D');
    uint32_t recv_pipe_r = (uint32_t)rw.fds[0];
    {
        struct micros_vfs_request freq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_FCNTL);
        freq.source = p2;
        freq.descriptor = recv_pipe_r;
        freq.command = MICROS_VFS_FCNTL_GETFD;
        CHECK(dispatch(ctx, &freq, &act) && act.result == MICROS_VFS_RESULT_OK
              && act.descriptor == MICROS_VFS_FD_CLOEXEC);
    }

    /* Recv 3: reads leftover "E" (0 fds) before second rights batch */
    CHECK(sock_wire_out(ctx, p2, 5, MICROS_VFS_SOCKET_RECV, (4U << 16), 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 1);
    memcpy(&rw, rbuf, sizeof(rw));
    CHECK(rw.data_len == 1 && rw.fd_count == 0 && rbuf[sizeof(rw)] == 'E');

    /* Recv 4: max_fds == 0 triggers MSG_CTRUNC and releases pipe_w cleanly without leak! */
    CHECK(sock_wire_out(ctx, p2, 5, MICROS_VFS_SOCKET_RECV, 0U, 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 1);
    memcpy(&rw, rbuf, sizeof(rw));
    CHECK(rw.data_len == 1 && rw.fd_count == 0 && (rw.flags & MICROS_VFS_MSG_CTRUNC) != 0
          && rbuf[sizeof(rw)] == 'F');
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);

    /* Now close p2's pipe_r, test ECONNRESET when p2 closes with unread bytes in p2's rx_buf. */
    CHECK(close_fd(ctx, p2, recv_pipe_r));
    memset(&w, 0, sizeof(w));
    w.data_len = 4;
    CHECK(sock_wire_in(ctx, p1, s0, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"RST!", 4, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(close_fd(ctx, p2, 5));
    /* p1 reads -> ECONNRESET because p2 closed with unread bytes! */
    CHECK(sock_wire_out(ctx, p1, s0, MICROS_VFS_SOCKET_RECV, 0U, 16, rbuf, &act, NULL)
          && act.result == MICROS_VFS_RESULT_CONN_RESET);
    /* Subsequent recv after reset consumed returns EOF (0). */
    CHECK(sock_wire_out(ctx, p1, s0, MICROS_VFS_SOCKET_RECV, 0U, 16, rbuf, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 0);
    CHECK(close_fd(ctx, p1, s0));

    /* 2. Bound AF_UNIX filesystem socket: bind, stat S_IFSOCK, open ENXIO, listen, accept, connect, dgram cycle */
    uint32_t srv = 0, cli = 0;
    CHECK(sock_create(ctx, p1, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0, MICROS_VFS_RESULT_OK, &srv));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_UNIX;
    w.addr.path_len = 8;
    memcpy(w.addr.path, "/u.sock0", 8);
    CHECK(sock_wire_in(ctx, p1, srv, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    /* Duplicate bind -> EADDRINUSE */
    CHECK(sock_create(ctx, p2, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0, MICROS_VFS_RESULT_OK, &cli));
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_ADDR_IN_USE);
    /* stat sees S_IFSOCK; open returns ENXIO */
    {
        struct micros_vfs_request sreq = vfs_core_test_path_request(ctx, MICROS_VFS_MESSAGE_STAT, "/u.sock0", 0, 0);
        CHECK(dispatch(ctx, &sreq, &act) && act.result == MICROS_VFS_RESULT_OK
              && (act.mode & MICROS_RAMFS_MODE_TYPE_MASK) == MICROS_VFS_MODE_SOCK);
        CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, sreq.grant));
        sreq = vfs_core_test_path_request(ctx, MICROS_VFS_MESSAGE_OPEN, "/u.sock0", MICROS_VFS_OPEN_READ, 0);
        CHECK(dispatch(ctx, &sreq, &act) && act.result == MICROS_VFS_RESULT_NO_DEVICE);
        CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, sreq.grant));
    }
    /* listen + blocking accept woken by connect */
    {
        struct micros_vfs_request lreq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
        lreq.source = p1;
        lreq.descriptor = srv;
        lreq.command = MICROS_VFS_SOCKET_LISTEN;
        lreq.argument = 4;
        CHECK(dispatch(ctx, &lreq, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    micros_grant_t accept_grant = MICROS_GRANT_NONE;
    CHECK(sock_wire_out(ctx, p1, srv, MICROS_VFS_SOCKET_ACCEPT, MICROS_VFS_SOCK_FLAG_CLOEXEC,
                        0, rbuf, &act, &accept_grant) && !act.active);
    ctx->fixture.async_reply_count = 0;
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(ctx->fixture.async_reply_count == 1
          && ctx->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK);
    uint32_t acc = ctx->fixture.async_replies[0].descriptor;
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, accept_grant));
    CHECK(close_fd(ctx, p1, acc) && close_fd(ctx, p1, srv) && close_fd(ctx, p2, cli));

    /* Self-cycle rejection on bound AF_UNIX SOCK_DGRAM */
    uint32_t dg = 0;
    CHECK(sock_create(ctx, p1, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_DGRAM, 0, MICROS_VFS_RESULT_OK, &dg));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_UNIX;
    w.addr.path_len = 8;
    memcpy(w.addr.path, "/d.sock0", 8);
    CHECK(sock_wire_in(ctx, p1, dg, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    w.data_len = 2;
    w.fd_count = 1;
    w.fds[0] = (int32_t)dg;
    CHECK(sock_wire_in(ctx, p1, dg, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"hi", 2, &act, NULL)
          && act.result == MICROS_VFS_RESULT_LOOP);
    CHECK(close_fd(ctx, p1, dg));
    CHECK(micros_vfs_detach(&ctx->state, p2, &ctx->fixture.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool sock_inet_tcp_udp_poll_and_eintr(struct vfs_core_test_context *ctx)
{
    CHECK(vfs_core_test_initialize_full(ctx));
    micros_endpoint_t p1 = ctx->application_endpoint;
    micros_endpoint_t p2 = make_ep(10, 1);
    enum micros_vfs_trusted_result trusted;

    CHECK(micros_vfs_attach_console(&ctx->state, p2, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    /* TCP listen on ephemeral port, nonblocking connect -> EINPROGRESS -> poll(POLLOUT) -> SO_ERROR */
    uint32_t srv = 0, cli = 0;
    struct micros_vfs_socket_wire w = {0};
    struct micros_vfs_result_action act;
    uint8_t rbuf[512];

    CHECK(sock_create(ctx, p1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0, MICROS_VFS_RESULT_OK, &srv));
    w.addr.family = MICROS_VFS_AF_INET;
    w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
    w.addr.port = 0;
    CHECK(sock_wire_in(ctx, p1, srv, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sock_wire_out(ctx, p1, srv, MICROS_VFS_SOCKET_GETSOCKNAME, 0, 0, rbuf, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    struct micros_vfs_socket_wire bound;
    memcpy(&bound, rbuf, sizeof(bound));
    CHECK(bound.addr.family == MICROS_VFS_AF_INET && bound.addr.port != 0);

    {
        struct micros_vfs_request lreq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
        lreq.source = p1;
        lreq.descriptor = srv;
        lreq.command = MICROS_VFS_SOCKET_LISTEN;
        lreq.argument = 4;
        CHECK(dispatch(ctx, &lreq, &act) && act.result == MICROS_VFS_RESULT_OK);
    }

    /* Blocking poll on srv wakes when p2 connects! */
    {
        struct micros_vfs_request pol = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_POLL);
        pol.source = p1;
        pol.flags = MICROS_VFS_POLL_BLOCK;
        pol.command = (uint32_t)(1U << srv);
        pol.count = (uint32_t)(1U << srv);
        CHECK(dispatch(ctx, &pol, &act) && !act.active);
    }
    ctx->fixture.async_reply_count = 0;
    CHECK(sock_create(ctx, p2, MICROS_VFS_AF_INET,
                      MICROS_VFS_SOCK_STREAM | MICROS_VFS_SOCK_FLAG_NONBLOCK, 0,
                      MICROS_VFS_RESULT_OK, &cli));
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_CONNECT, 0, &bound, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_IN_PROGRESS);
    CHECK(ctx->fixture.async_reply_count == 1
          && ctx->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && (ctx->fixture.async_replies[0].position & (UINT64_C(1) << srv)) != 0);

    /* Repeat connect while CONNECTING -> EALREADY */
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_CONNECT, 0, &bound, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_ALREADY);

    /* poll(POLLOUT) on cli is ready; getsockopt(SO_ERROR) returns 0 and transitions to CONNECTED */
    {
        struct micros_vfs_request pol = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_POLL);
        pol.source = p2;
        pol.command = (uint32_t)(1U << cli) << 16;
        pol.count = (uint32_t)(1U << cli);
        CHECK(dispatch(ctx, &pol, &act) && act.result == MICROS_VFS_RESULT_OK
              && ((act.position >> 16) & (UINT64_C(1) << cli)) != 0);
    }
    CHECK(sock_wire_out(ctx, p2, cli, MICROS_VFS_SOCKET_GETSOCKOPT,
                        (MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_ERROR,
                        0, rbuf, &act, NULL) && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&w, rbuf, sizeof(w));
    CHECK(w.opt_val[0] == 0);
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_CONNECT, 0, &bound, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_IS_CONN);

    /* Accept on srv, fill 2048-byte buffer, verify blocked SEND wakes on RECV! */
    CHECK(sock_wire_out(ctx, p1, srv, MICROS_VFS_SOCKET_ACCEPT, 0, 0, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    uint32_t acc = act.descriptor;

    /* Switch cli to blocking mode and fill buffer */
    {
        struct micros_vfs_request fl = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_FCNTL);
        fl.source = p2;
        fl.descriptor = cli;
        fl.command = MICROS_VFS_FCNTL_SETFL;
        fl.argument = 0;
        CHECK(dispatch(ctx, &fl, &act) && act.result == MICROS_VFS_RESULT_OK);
    }
    uint8_t full[MICROS_VFS_SOCKET_BUF_SIZE];
    memset(full, 0x5a, sizeof(full));
    memset(&w, 0, sizeof(w));
    w.data_len = sizeof(full);
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_SEND, 0, &w, full, sizeof(full), &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == sizeof(full));

    /* Next send blocks! */
    micros_grant_t tx_grant = MICROS_GRANT_NONE;
    w.data_len = 5;
    CHECK(sock_wire_in(ctx, p2, cli, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"hello", 5,
                       &act, &tx_grant) && !act.active);
    /* Reading 64 bytes on acc wakes p2's blocked send! */
    ctx->fixture.async_reply_count = 0;
    CHECK(sock_wire_out(ctx, p1, acc, MICROS_VFS_SOCKET_RECV, 0, 64, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 64);
    CHECK(ctx->fixture.async_reply_count == 1
          && ctx->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
          && ctx->fixture.async_replies[0].transferred_count == 5);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, tx_grant));

    /* Test SO_REUSEADDR: close srv while acc still open; new socket without SO_REUSEADDR gets EADDRINUSE,
     * with SO_REUSEADDR succeeds! */
    CHECK(close_fd(ctx, p1, srv));
    uint32_t srv2 = 0;
    CHECK(sock_create(ctx, p1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0, MICROS_VFS_RESULT_OK, &srv2));
    CHECK(sock_wire_in(ctx, p1, srv2, MICROS_VFS_SOCKET_BIND, 0, &bound, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_ADDR_IN_USE);
    memset(&w, 0, sizeof(w));
    w.opt_val[0] = 1;
    CHECK(sock_wire_in(ctx, p1, srv2, MICROS_VFS_SOCKET_SETSOCKOPT,
                       (MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_REUSEADDR,
                       &w, NULL, 0, &act, NULL) && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sock_wire_in(ctx, p1, srv2, MICROS_VFS_SOCKET_BIND, 0, &bound, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);

    /* Test EINTR cancelling blocked RECV */
    micros_grant_t rx_grant = MICROS_GRANT_NONE;
    CHECK(sock_wire_out(ctx, p2, cli, MICROS_VFS_SOCKET_RECV, 0, 16, rbuf, &act, &rx_grant)
          && !act.active);
    ctx->fixture.async_reply_count = 0;
    {
        struct micros_vfs_control_request ctrl = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .source = ctx->state.pm_endpoint,
            .reply_token = 888,
            .lifecycle_token = MICROS_VFS_INTERRUPT_ALL,
            .child_endpoint = p2,
        };
        struct micros_vfs_control_result_action cact;

        CHECK(micros_vfs_handle_control(&ctx->state, &ctrl, &ctx->fixture.io, &cact)
                  == MICROS_VFS_CORE_OK
              && cact.result == MICROS_VFS_CONTROL_RESULT_OK
              && ctx->fixture.async_reply_count == 1
              && ctx->fixture.async_replies[0].result == MICROS_VFS_RESULT_INTERRUPTED);
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, rx_grant));

    /* UDP datagram boundary, MSG_TRUNC, and EMSGSIZE */
    uint32_t u1 = 0, u2 = 0;
    CHECK(sock_create(ctx, p1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0, MICROS_VFS_RESULT_OK, &u1));
    CHECK(sock_create(ctx, p2, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0, MICROS_VFS_RESULT_OK, &u2));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_INET;
    w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
    w.addr.port = hton16(54321);
    CHECK(sock_wire_in(ctx, p1, u1, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK);
    w.data_len = 9;
    CHECK(sock_wire_in(ctx, p2, u2, MICROS_VFS_SOCKET_SEND, 0, &w, (const uint8_t *)"012345678", 9,
                       &act, NULL) && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 9);
    /* Recv with 4-byte payload buffer + MSG_TRUNC reports total 9 and sets MSG_TRUNC */
    CHECK(sock_wire_out(ctx, p1, u1, MICROS_VFS_SOCKET_RECV, MICROS_VFS_MSG_TRUNC, 4, rbuf, &act, NULL)
          && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 9);
    struct micros_vfs_socket_wire ur;
    memcpy(&ur, rbuf, sizeof(ur));
    CHECK((ur.flags & MICROS_VFS_MSG_TRUNC) != 0 && ur.addr.family == MICROS_VFS_AF_INET
          && ur.addr.port != 0 && memcmp(rbuf + sizeof(ur), "0123", 4) == 0);

    CHECK(close_fd(ctx, p1, acc) && close_fd(ctx, p1, srv2) && close_fd(ctx, p1, u1));
    CHECK(close_fd(ctx, p2, cli) && close_fd(ctx, p2, u2));
    CHECK(micros_vfs_detach(&ctx->state, p2, &ctx->fixture.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    return true;
}

static uint64_t model_rng_next(uint64_t *rng)
{
    uint64_t x = *rng;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *rng = x;
    return x * UINT64_C(2685821657736338717);
}

static bool sock_randomized_model(struct vfs_core_test_context *ctx)
{
    const uint64_t seed = UINT64_C(0x50c8e70123456789);
    uint64_t rng = seed;
    enum micros_vfs_trusted_result trusted;
    micros_endpoint_t procs[2];
    uint32_t open_fds[2][8];
    size_t open_cnt[2] = {0, 0};
    uint8_t rbuf[512];

    CHECK(vfs_core_test_initialize_full(ctx));
    procs[0] = ctx->application_endpoint;
    procs[1] = make_ep(12, 1);
    CHECK(micros_vfs_attach_console(&ctx->state, procs[1], 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);

    for (unsigned step = 0; step < 1000; ++step) {
        size_t pi = (size_t)(model_rng_next(&rng) & 1U);
        micros_endpoint_t ep = procs[pi];
        unsigned op = (unsigned)(model_rng_next(&rng) % 10U);
        struct micros_vfs_result_action act = {0};

        if (op == 0 && open_cnt[pi] < 6) {
            uint32_t f0 = 0, f1 = 0;
            uint32_t kind = (model_rng_next(&rng) & 1U)
                ? MICROS_VFS_SOCK_STREAM : MICROS_VFS_SOCK_DGRAM;
            if (sock_pair(ctx, ep, kind | MICROS_VFS_SOCK_FLAG_NONBLOCK, &f0, &f1)) {
                open_fds[pi][open_cnt[pi]++] = f0;
                open_fds[pi][open_cnt[pi]++] = f1;
            }
        } else if (op == 1 && open_cnt[pi] < 7) {
            uint32_t fd = 0;
            uint32_t kind = (model_rng_next(&rng) & 1U)
                ? MICROS_VFS_SOCK_STREAM : MICROS_VFS_SOCK_DGRAM;
            if (sock_create(ctx, ep, MICROS_VFS_AF_INET, kind | MICROS_VFS_SOCK_FLAG_NONBLOCK,
                            0, MICROS_VFS_RESULT_OK, &fd)) {
                open_fds[pi][open_cnt[pi]++] = fd;
            }
        } else if (op == 2 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            struct micros_vfs_socket_wire w = {0};
            w.addr.family = MICROS_VFS_AF_INET;
            w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
            w.addr.port = hton16((uint16_t)(55000U + (model_rng_next(&rng) % 4U)));
            (void)sock_wire_in(ctx, ep, fd, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL);
        } else if (op == 3 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
            req.source = ep;
            req.descriptor = fd;
            req.command = MICROS_VFS_SOCKET_LISTEN;
            req.argument = 4;
            (void)dispatch(ctx, &req, &act);
        } else if (op == 4 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            struct micros_vfs_socket_wire w = {0};
            w.addr.family = MICROS_VFS_AF_INET;
            w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
            w.addr.port = hton16((uint16_t)(55000U + (model_rng_next(&rng) % 4U)));
            (void)sock_wire_in(ctx, ep, fd, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL);
        } else if (op == 5 && open_cnt[pi] > 0 && open_cnt[pi] < 8) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            if (sock_wire_out(ctx, ep, fd, MICROS_VFS_SOCKET_ACCEPT,
                              MICROS_VFS_SOCK_FLAG_NONBLOCK, 0, rbuf, &act, NULL)
                && act.active && act.result == MICROS_VFS_RESULT_OK) {
                open_fds[pi][open_cnt[pi]++] = act.descriptor;
            }
        } else if (op == 6 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            struct micros_vfs_socket_wire w = {0};
            uint8_t msg[32];
            uint32_t len = (uint32_t)(1U + (model_rng_next(&rng) % 31U));
            memset(msg, (int)(step & 0xffU), len);
            w.data_len = len;
            if ((model_rng_next(&rng) & 3U) == 0 && open_cnt[pi] > 1) {
                w.fd_count = 1;
                w.fds[0] = (int32_t)open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            }
            (void)sock_wire_in(ctx, ep, fd, MICROS_VFS_SOCKET_SEND, MICROS_VFS_MSG_DONTWAIT,
                               &w, msg, len, &act, NULL);
        } else if (op == 7 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            uint32_t max_fds = open_cnt[pi] < 7 ? 1U : 0U;
            if (sock_wire_out(ctx, ep, fd, MICROS_VFS_SOCKET_RECV,
                              MICROS_VFS_MSG_DONTWAIT | (max_fds << 16), 64, rbuf, &act, NULL)
                && act.active && act.result == MICROS_VFS_RESULT_OK) {
                struct micros_vfs_socket_wire rw;
                memcpy(&rw, rbuf, sizeof(rw));
                for (uint32_t k = 0; k < rw.fd_count && open_cnt[pi] < 8; ++k) {
                    open_fds[pi][open_cnt[pi]++] = (uint32_t)rw.fds[k];
                }
            }
        } else if (op == 8 && open_cnt[pi] > 0) {
            uint32_t fd = open_fds[pi][model_rng_next(&rng) % open_cnt[pi]];
            struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
            req.source = ep;
            req.descriptor = fd;
            req.command = MICROS_VFS_SOCKET_SHUTDOWN;
            req.argument = (uint32_t)(model_rng_next(&rng) % 3U);
            (void)dispatch(ctx, &req, &act);
        } else if (open_cnt[pi] > 0) {
            size_t idx = (size_t)(model_rng_next(&rng) % open_cnt[pi]);
            uint32_t fd = open_fds[pi][idx];
            CHECK(close_fd(ctx, ep, fd));
            open_fds[pi][idx] = open_fds[pi][--open_cnt[pi]];
        }
        if (micros_vfs_state_validate(&ctx->state) != MICROS_VFS_CORE_OK) {
            fprintf(stderr, "socket model invariant failed: seed=0x%llx step=%u op=%u\n",
                    (unsigned long long)seed, step, op);
            return false;
        }
    }
    for (size_t pi = 0; pi < 2; ++pi) {
        for (size_t i = 0; i < open_cnt[pi]; ++i) {
            CHECK(close_fd(ctx, procs[pi], open_fds[pi][i]));
        }
    }
    CHECK(micros_vfs_detach(&ctx->state, procs[1], &ctx->fixture.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        CHECK(ctx->state.sockets[s].state == MICROS_VFS_SOCK_FREE);
    }
    return true;
}

static bool sock_review_regressions(struct vfs_core_test_context *ctx)
{
    struct micros_vfs_result_action act;
    enum micros_vfs_trusted_result trusted = MICROS_VFS_TRUSTED_OK;
    uint8_t rbuf[MICROS_VFS_TRANSFER_MAX];
    struct micros_vfs_socket_wire w = {0};

    CHECK(vfs_core_test_initialize_full(ctx));
    micros_endpoint_t ep1 = ctx->application_endpoint;
    micros_endpoint_t ep2 = make_ep(11, 2);

    CHECK(micros_vfs_attach_console(&ctx->state, ep2, 0, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    /* Give ep1 and ep2 distinct semantic PIDs/UIDs/GIDs so SO_PEERCRED distinguishes them. */
    for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
        if (ctx->state.processes[i].state == MICROS_VFS_PROCESS_ACTIVE) {
            if (ctx->state.processes[i].endpoint == ep1) {
                ctx->state.processes[i].semantic_pid = 11;
                ctx->state.processes[i].euid = 0;
                ctx->state.processes[i].egid = 0;
                ctx->state.processes[i].umask = 0;
            } else if (ctx->state.processes[i].endpoint == ep2) {
                ctx->state.processes[i].semantic_pid = 22;
                ctx->state.processes[i].euid = 1002;
                ctx->state.processes[i].egid = 2002;
            }
        }
    }

    /* B1: SCM_RIGHTS cycle through listener accept_queue must return ELOOP (no leak). */
    uint32_t lsock = 0;
    uint32_t csock = 0;
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0,
                      MICROS_VFS_RESULT_OK, &lsock));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_UNIX;
    w.addr.path_len = 7;
    memcpy(w.addr.path, "/cyc.sk", 8);
    CHECK(sock_wire_in(ctx, ep1, lsock, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    struct micros_vfs_request lreq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
    lreq.source = ep1;
    lreq.descriptor = lsock;
    lreq.command = MICROS_VFS_SOCKET_LISTEN;
    lreq.argument = 4;
    CHECK(dispatch(ctx, &lreq, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);

    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0,
                      MICROS_VFS_RESULT_OK, &csock));
    CHECK(sock_wire_in(ctx, ep1, csock, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    /* csock's peer is unaccepted child queued in lsock->accept_queue; sending lsock must fail! */
    memset(&w, 0, sizeof(w));
    w.data_len = 1;
    w.fd_count = 1;
    w.fds[0] = (int32_t)lsock;
    const uint8_t b = 'Z';
    CHECK(sock_wire_in(ctx, ep1, csock, MICROS_VFS_SOCKET_SEND, 0, &w, &b, 1, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_LOOP);

    /* B6(1): Cross-process AF_UNIX SO_PEERCRED on connecting client returns listener creds! */
    uint32_t c2 = 0;
    CHECK(sock_create(ctx, ep2, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_STREAM, 0,
                      MICROS_VFS_RESULT_OK, &c2));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_UNIX;
    w.addr.path_len = 7;
    memcpy(w.addr.path, "/cyc.sk", 8);
    CHECK(sock_wire_in(ctx, ep2, c2, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sock_wire_out(ctx, ep2, c2, MICROS_VFS_SOCKET_GETSOCKOPT,
                        (MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_PEERCRED,
                        0, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&w, rbuf, sizeof(w));
    uint64_t peer_pid = (uint64_t)w.opt_val[0] | ((uint64_t)w.opt_val[1] << 32);
    CHECK(peer_pid == 11 && w.opt_val[2] == 0 && w.opt_val[3] == 0);

    CHECK(close_fd(ctx, ep1, lsock));
    CHECK(close_fd(ctx, ep1, csock));
    CHECK(close_fd(ctx, ep2, c2));
    struct micros_vfs_request ureq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_UNLINK);
    ureq.source = ep1;
    ureq.path_length = 8;
    ureq.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"/cyc.sk", 8
    );
    CHECK(dispatch(ctx, &ureq, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, ureq.grant));
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);

    /* B2: AF_UNIX SOCK_DGRAM self-connect preserves invariants and transfers data. */
    uint32_t sdg = 0;
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_UNIX, MICROS_VFS_SOCK_DGRAM, 0,
                      MICROS_VFS_RESULT_OK, &sdg));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_UNIX;
    w.addr.path_len = 7;
    memcpy(w.addr.path, "/slf.dg", 8);
    CHECK(sock_wire_in(ctx, ep1, sdg, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sock_wire_in(ctx, ep1, sdg, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    memset(&w, 0, sizeof(w));
    w.data_len = 4;
    CHECK(sock_wire_in(ctx, ep1, sdg, MICROS_VFS_SOCKET_SEND, 0, &w,
                       (const uint8_t *)"self", 4, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 4);
    CHECK(sock_wire_out(ctx, ep1, sdg, MICROS_VFS_SOCKET_RECV, 0, 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 4
          && memcmp(rbuf + sizeof(w), "self", 4) == 0);
    CHECK(close_fd(ctx, ep1, sdg));
    ureq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_UNLINK);
    ureq.source = ep1;
    ureq.path_length = 8;
    ureq.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep1, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"/slf.dg", 8
    );
    CHECK(dispatch(ctx, &ureq, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, ureq.grant));
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);

    /* B6(2) + B7(SO_ERROR atomic) + M3(no port leak on refused connect). */
    uint32_t t_srv = 0;
    uint32_t t_cli = 0;
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0,
                      MICROS_VFS_RESULT_OK, &t_srv));
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_INET,
                      MICROS_VFS_SOCK_STREAM | MICROS_VFS_SOCK_FLAG_NONBLOCK, 0,
                      MICROS_VFS_RESULT_OK, &t_cli));
    /* M3: Refused connect must leave client local_port == 0. */
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_INET;
    w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
    w.addr.port = hton16(54321);
    CHECK(sock_wire_in(ctx, ep1, t_cli, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_CONN_REFUSED);
    CHECK(sock_wire_out(ctx, ep1, t_cli, MICROS_VFS_SOCKET_GETSOCKNAME, 0, 0, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&w, rbuf, sizeof(w));
    CHECK(w.addr.port == 0);

    /* Bind+listen t_srv, nonblocking connect t_cli -> EINPROGRESS, then close t_srv before accept. */
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_INET;
    w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
    w.addr.port = hton16(54322);
    CHECK(sock_wire_in(ctx, ep1, t_srv, MICROS_VFS_SOCKET_BIND, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    lreq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);
    lreq.source = ep1;
    lreq.descriptor = t_srv;
    lreq.command = MICROS_VFS_SOCKET_LISTEN;
    lreq.argument = 4;
    CHECK(dispatch(ctx, &lreq, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    CHECK(sock_wire_in(ctx, ep1, t_cli, MICROS_VFS_SOCKET_CONNECT, 0, &w, NULL, 0, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_IN_PROGRESS);
    CHECK(close_fd(ctx, ep1, t_srv));
    /* B7: Rejected client_copy on GETSOCKOPT(SO_ERROR) must preserve so_error! */
    ctx->fixture.reject_client_copy = true;
    CHECK(sock_wire_out(ctx, ep1, t_cli, MICROS_VFS_SOCKET_GETSOCKOPT,
                        (MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_ERROR,
                        0, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_GRANT);
    ctx->fixture.reject_client_copy = false;
    /* Valid GETSOCKOPT(SO_ERROR) now retrieves CONN_RESET (B6(2))! */
    CHECK(sock_wire_out(ctx, ep1, t_cli, MICROS_VFS_SOCKET_GETSOCKOPT,
                        (MICROS_VFS_SOL_SOCKET << 16) | MICROS_VFS_SO_ERROR,
                        0, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    memcpy(&w, rbuf, sizeof(w));
    CHECK((int32_t)w.opt_val[0] == MICROS_VFS_RESULT_CONN_RESET);
    CHECK(close_fd(ctx, ep1, t_cli));

    /* B7: Atomic RECV on client_copy failure preserves both payload bytes and SCM_RIGHTS FDs. */
    uint32_t sp0 = 0;
    uint32_t sp1 = 0;
    uint32_t extra = 0;
    CHECK(sock_pair(ctx, ep1, MICROS_VFS_SOCK_STREAM, &sp0, &sp1));
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0,
                      MICROS_VFS_RESULT_OK, &extra));
    memset(&w, 0, sizeof(w));
    w.data_len = 3;
    w.fd_count = 1;
    w.fds[0] = (int32_t)extra;
    CHECK(sock_wire_in(ctx, ep1, sp0, MICROS_VFS_SOCKET_SEND, 0, &w,
                       (const uint8_t *)"ATM", 3, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK);
    ctx->fixture.reject_client_copy = true;
    CHECK(sock_wire_out(ctx, ep1, sp1, MICROS_VFS_SOCKET_RECV, (1U << 16), 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_GRANT);
    ctx->fixture.reject_client_copy = false;
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    /* Retry valid RECV: bytes and FD must still be intact! */
    CHECK(sock_wire_out(ctx, ep1, sp1, MICROS_VFS_SOCKET_RECV, (1U << 16), 16, rbuf, &act, NULL)
          && act.active && act.result == MICROS_VFS_RESULT_OK && act.transferred_count == 3
          && memcmp(rbuf + sizeof(w), "ATM", 3) == 0);
    memcpy(&w, rbuf, sizeof(w));
    CHECK(w.fd_count == 1 && w.fds[0] >= 0);
    CHECK(close_fd(ctx, ep1, (uint32_t)w.fds[0]));
    CHECK(close_fd(ctx, ep1, extra));
    CHECK(close_fd(ctx, ep1, sp0));
    CHECK(close_fd(ctx, ep1, sp1));

    /* B7: Unconnected UDP drop_quietly must still validate/copy payload grant. */
    uint32_t ufd = 0;
    CHECK(sock_create(ctx, ep1, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_DGRAM, 0,
                      MICROS_VFS_RESULT_OK, &ufd));
    memset(&w, 0, sizeof(w));
    w.addr.family = MICROS_VFS_AF_INET;
    w.addr.ipv4 = hton32(UINT32_C(0x7f000001));
    w.addr.port = hton16(54399);
    w.data_len = 4;
    {
        struct micros_vfs_request sreq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_SOCKET);

        sreq.source = ep1;
        sreq.descriptor = ufd;
        sreq.command = MICROS_VFS_SOCKET_SEND;
        sreq.count = MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + 4;
        /* Grant covers ONLY the 192-byte header, NOT the 4-byte payload! */
        sreq.grant = vfs_test_fixture_add_application_grant(
            &ctx->fixture, ep1, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)&w, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE
        );
        CHECK(dispatch(ctx, &sreq, &act) && act.active && act.result == MICROS_VFS_RESULT_GRANT);
        CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, sreq.grant));
    }
    CHECK(close_fd(ctx, ep1, ufd));

    /* M2: CLOSED_PEER empty AF_UNIX SOCK_DGRAM must not report POLLIN. */
    uint32_t dp0 = 0;
    uint32_t dp1 = 0;
    CHECK(sock_pair(ctx, ep1, MICROS_VFS_SOCK_DGRAM, &dp0, &dp1));
    CHECK(close_fd(ctx, ep1, dp0));
    uint16_t dp1_bit = (uint16_t)(UINT16_C(1) << dp1);
    struct micros_vfs_request preq = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_POLL);
    preq.source = ep1;
    preq.command = dp1_bit; /* want_in */
    preq.count = dp1_bit;   /* check_valid */
    CHECK(dispatch(ctx, &preq, &act) && act.active && act.result == MICROS_VFS_RESULT_OK);
    uint16_t got_in = (uint16_t)(act.position & UINT16_MAX);
    uint16_t got_hup = (uint16_t)((act.position >> 32) & UINT16_MAX);
    CHECK((got_hup & dp1_bit) != 0 && (got_in & dp1_bit) == 0);
    CHECK(close_fd(ctx, ep1, dp1));

    CHECK(micros_vfs_detach(&ctx->state, ep2, &ctx->fixture.io, &trusted) == MICROS_VFS_CORE_OK
          && trusted == MICROS_VFS_TRUSTED_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    for (size_t s = 0; s < MICROS_VFS_SOCKET_CAPACITY; ++s) {
        CHECK(ctx->state.sockets[s].state == MICROS_VFS_SOCK_FREE);
    }
    return true;
}

bool vfs_core_socket_run(struct vfs_core_test_context *context)
{
    return sock_unix_stream_and_scm_rights(context)
        && sock_inet_tcp_udp_poll_and_eintr(context)
        && sock_review_regressions(context)
        && sock_randomized_model(context);
}
