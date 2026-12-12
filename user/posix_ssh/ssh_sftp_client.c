#define _XOPEN_SOURCE 700

#include "user/posix_ssh/ssh_sftp.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    SFTP_RX_STREAM_CAP = SFTP_MAX_PACKET + 32768,
    SFTP_MAX_RECURSION = 16,
};

struct sftp_cli {
    struct ssh_conn *conn;
    int sock;
    int timeout_ms;
    uint32_t peer_chan;
    uint32_t peer_win;
    uint32_t peer_max_pkt;
    uint32_t local_win;
    uint32_t next_id;
    bool eof;
    bool closed;
    char cwd[512];

    uint8_t *out_pkt;    /* SSH_CHAN_MAX_PACKET + 64 */
    uint8_t *tx_sftp;    /* 4 + SFTP_MAX_PACKET */
    uint8_t *rx_sftp;    /* SFTP_MAX_PACKET */
    uint8_t *rx_stream;  /* SFTP_RX_STREAM_CAP */
    size_t rx_off;
    size_t rx_len;
    uint8_t *io_buf;     /* SFTP_CLIENT_CHUNK */
};

static bool sftp_parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

/* ==================== SSH-2 Channel Framing for SFTP ==================== */

static void sftp_replenish_window(struct sftp_cli *sc)
{
    size_t buffered = sc->rx_len - sc->rx_off;
    uint32_t target = (buffered < SSH_CHAN_WINDOW_INIT)
        ? (uint32_t)(SSH_CHAN_WINDOW_INIT - buffered) : 0U;

    if (target > sc->local_win && (target - sc->local_win) >= SSH_CHAN_WINDOW_INIT / 2U) {
        uint32_t add = target - sc->local_win;
        uint8_t wb_buf[16];
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
        ssh_put_u8(&wb, SSH_MSG_CHANNEL_WINDOW_ADJUST);
        ssh_put_u32(&wb, sc->peer_chan);
        ssh_put_u32(&wb, add);
        if (ssh_conn_send_packet(sc->conn, wb_buf, wb.len, 2000)) {
            sc->local_win += add;
        }
    }
}

/* Pump one SSH packet from the channel; appends CHANNEL_DATA to rx_stream. */
static bool sftp_pump_ssh_packet(struct sftp_cli *sc)
{
    size_t rlen = 0U;

    if (!ssh_conn_recv_packet(sc->conn, &rlen, sc->timeout_ms) || rlen < 1U) {
        sc->eof = true;
        return false;
    }
    uint8_t mt = sc->conn->pkt_buf[0];
    struct ssh_buf rb;

    ssh_rbuf_init(&rb, sc->conn->pkt_buf + 1U, rlen - 1U);
    if (mt == SSH_MSG_GLOBAL_REQUEST) {
        char gn[64];
        bool wr = false;

        if (ssh_get_cstr_copy(&rb, gn, sizeof(gn)) && ssh_get_bool(&rb, &wr) && wr) {
            uint8_t rf = SSH_MSG_REQUEST_FAILURE;

            (void)ssh_conn_send_packet(sc->conn, &rf, 1U, 2000);
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_WINDOW_ADJUST) {
        uint32_t rcpt = 0U, adj = 0U;

        if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &adj) && rcpt == 0U) {
            if (adj > UINT32_MAX - sc->peer_win) sc->peer_win = UINT32_MAX;
            else sc->peer_win += adj;
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_DATA) {
        uint32_t rcpt = 0U;
        const uint8_t *dp = NULL;
        size_t dl = 0U;

        if (!ssh_get_u32(&rb, &rcpt) || !ssh_get_str(&rb, &dp, &dl) || rcpt != 0U) {
            return true;
        }
        if (sc->local_win >= (uint32_t)dl) sc->local_win -= (uint32_t)dl;
        else sc->local_win = 0U;
        if (sc->rx_off > 0U && sc->rx_len > sc->rx_off) {
            memmove(sc->rx_stream, sc->rx_stream + sc->rx_off, sc->rx_len - sc->rx_off);
            sc->rx_len -= sc->rx_off;
            sc->rx_off = 0U;
        } else if (sc->rx_off == sc->rx_len) {
            sc->rx_off = 0U;
            sc->rx_len = 0U;
        }
        if (dl > SFTP_RX_STREAM_CAP - sc->rx_len) {
            return false;
        }
        if (dl > 0U) {
            memcpy(sc->rx_stream + sc->rx_len, dp, dl);
            sc->rx_len += dl;
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_EXTENDED_DATA) {
        uint32_t rcpt = 0U, dtype = 0U;
        const uint8_t *dp = NULL;
        size_t dl = 0U;

        if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &dtype) && ssh_get_str(&rb, &dp, &dl) && rcpt == 0U) {
            if (sc->local_win >= (uint32_t)dl) sc->local_win -= (uint32_t)dl;
            else sc->local_win = 0U;
            sftp_replenish_window(sc);
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_REQUEST) {
        uint32_t rcpt = 0U;
        char rt[32];
        bool wr = false;

        if (ssh_get_u32(&rb, &rcpt) && ssh_get_cstr_copy(&rb, rt, sizeof(rt))
            && ssh_get_bool(&rb, &wr) && rcpt == 0U && wr) {
            uint8_t fb[16];
            struct ssh_buf wb;

            ssh_wbuf_init(&wb, fb, sizeof(fb));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_FAILURE);
            ssh_put_u32(&wb, sc->peer_chan);
            (void)ssh_conn_send_packet(sc->conn, fb, wb.len, 2000);
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_EOF) {
        uint32_t rcpt = 0U;

        if (ssh_get_u32(&rb, &rcpt) && rcpt == 0U) {
            sc->eof = true;
        }
        return true;
    }
    if (mt == SSH_MSG_CHANNEL_CLOSE) {
        uint32_t rcpt = 0U;

        if (ssh_get_u32(&rb, &rcpt) && rcpt == 0U) {
            sc->eof = true;
            sc->closed = true;
        }
        return false;
    }
    return true;
}

static bool sftp_chan_write_bytes(struct sftp_cli *sc, const uint8_t *buf, size_t len)
{
    size_t off = 0U;
    size_t lim = sc->peer_max_pkt > 32U ? (sc->peer_max_pkt - 32U) : 1024U;

    if (lim > SSH_CHAN_MAX_PACKET - 32U) lim = SSH_CHAN_MAX_PACKET - 32U;
    while (off < len) {
        while (sc->peer_win == 0U) {
            if (!sftp_pump_ssh_packet(sc) || sc->closed) {
                return false;
            }
        }
        size_t chunk = len - off;

        if (chunk > lim) chunk = lim;
        if (chunk > sc->peer_win) chunk = sc->peer_win;
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, sc->out_pkt, SSH_CHAN_MAX_PACKET + 64U);
        ssh_put_u8(&wb, SSH_MSG_CHANNEL_DATA);
        ssh_put_u32(&wb, sc->peer_chan);
        ssh_put_str(&wb, buf + off, chunk);
        if (wb.err || !ssh_conn_send_packet(sc->conn, sc->out_pkt, wb.len, sc->timeout_ms)) {
            return false;
        }
        sc->peer_win -= (uint32_t)chunk;
        off += chunk;
    }
    return true;
}

static bool sftp_chan_read_exact(struct sftp_cli *sc, uint8_t *out, size_t len)
{
    size_t got = 0U;

    while (got < len) {
        if (sc->rx_off < sc->rx_len) {
            size_t avail = sc->rx_len - sc->rx_off;
            size_t take = (len - got < avail) ? (len - got) : avail;

            memcpy(out + got, sc->rx_stream + sc->rx_off, take);
            sc->rx_off += take;
            got += take;
            if (sc->rx_off == sc->rx_len) {
                sc->rx_off = 0U;
                sc->rx_len = 0U;
            }
            sftp_replenish_window(sc);
            continue;
        }
        if (sc->eof || !sftp_pump_ssh_packet(sc)) {
            return false;
        }
    }
    return true;
}

static bool sftp_send_pkt(struct sftp_cli *sc, size_t payload_len)
{
    if (payload_len == 0U || payload_len > SFTP_MAX_PACKET) return false;
    sc->tx_sftp[0] = (uint8_t)((payload_len >> 24) & 0xffU);
    sc->tx_sftp[1] = (uint8_t)((payload_len >> 16) & 0xffU);
    sc->tx_sftp[2] = (uint8_t)((payload_len >> 8) & 0xffU);
    sc->tx_sftp[3] = (uint8_t)(payload_len & 0xffU);
    return sftp_chan_write_bytes(sc, sc->tx_sftp, 4U + payload_len);
}

static bool sftp_recv_pkt(struct sftp_cli *sc, uint8_t *type_out, size_t *len_out)
{
    uint8_t hdr[4];

    if (!sftp_chan_read_exact(sc, hdr, 4U)) return false;
    uint32_t plen = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16)
        | ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];

    if (plen == 0U || plen > SFTP_MAX_PACKET) return false;
    if (!sftp_chan_read_exact(sc, sc->rx_sftp, (size_t)plen)) return false;
    *type_out = sc->rx_sftp[0];
    *len_out = (size_t)plen;
    return true;
}

static void sftp_cli_close(struct sftp_cli *sc)
{
    if (sc == NULL) return;
    if (sc->conn != NULL) {
        if (!sc->closed) {
            uint8_t b1[16];
            struct ssh_buf wb;

            ssh_wbuf_init(&wb, b1, sizeof(b1));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_EOF);
            ssh_put_u32(&wb, sc->peer_chan);
            (void)ssh_conn_send_packet(sc->conn, b1, wb.len, 1000);

            ssh_wbuf_init(&wb, b1, sizeof(b1));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_CLOSE);
            ssh_put_u32(&wb, sc->peer_chan);
            (void)ssh_conn_send_packet(sc->conn, b1, wb.len, 1000);
        }
        ssh_conn_cleanup(sc->conn);
        free(sc->conn);
    }
    if (sc->sock >= 0) (void)close(sc->sock);
    free(sc->out_pkt);
    free(sc->tx_sftp);
    free(sc->rx_sftp);
    free(sc->rx_stream);
    free(sc->io_buf);
    free(sc);
}

static __attribute__((noinline)) struct sftp_cli *sftp_cli_open(
    const char *prog,
    const struct ssh_client_opts *o,
    const char *user_host
)
{
    struct ssh_conn *conn = NULL;
    int sock = -1;

    if (!ssh_client_connect_and_auth(prog, o, user_host, &conn, &sock)) {
        return NULL;
    }
    struct sftp_cli *sc = (struct sftp_cli *)calloc(1U, sizeof(*sc));

    if (sc == NULL) {
        ssh_conn_cleanup(conn);
        free(conn);
        (void)close(sock);
        return NULL;
    }
    sc->conn = conn;
    sc->sock = sock;
    sc->closed = true; /* Remains true until CHANNEL_OPEN_CONFIRMATION succeeds */
    sc->timeout_ms = (int)(o->timeout_s * 1000U);
    sc->local_win = SSH_CHAN_WINDOW_INIT;
    sc->out_pkt = (uint8_t *)malloc(SSH_CHAN_MAX_PACKET + 64U);
    sc->tx_sftp = (uint8_t *)malloc(4U + SFTP_MAX_PACKET);
    sc->rx_sftp = (uint8_t *)malloc(SFTP_MAX_PACKET);
    sc->rx_stream = (uint8_t *)malloc(SFTP_RX_STREAM_CAP);
    sc->io_buf = (uint8_t *)malloc(SFTP_CLIENT_CHUNK);
    if (sc->out_pkt == NULL || sc->tx_sftp == NULL || sc->rx_sftp == NULL
        || sc->rx_stream == NULL || sc->io_buf == NULL) {
        sftp_cli_close(sc);
        return NULL;
    }

    /* 1. Open "session" channel */
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, sc->out_pkt, 64U);
    ssh_put_u8(&wb, SSH_MSG_CHANNEL_OPEN);
    ssh_put_cstr(&wb, "session");
    ssh_put_u32(&wb, 0U);
    ssh_put_u32(&wb, SSH_CHAN_WINDOW_INIT);
    ssh_put_u32(&wb, SSH_CHAN_MAX_PACKET);
    if (wb.err || !ssh_conn_send_packet(conn, sc->out_pkt, wb.len, sc->timeout_ms)) {
        sftp_cli_close(sc);
        return NULL;
    }

    bool opened = false;

    while (!opened) {
        size_t rlen = 0U;

        if (!ssh_conn_recv_packet(conn, &rlen, sc->timeout_ms) || rlen < 1U) {
            sftp_cli_close(sc);
            return NULL;
        }
        if (conn->pkt_buf[0] == SSH_MSG_GLOBAL_REQUEST) {
            struct ssh_buf gr;
            char gn[64];
            bool wr = false;

            ssh_rbuf_init(&gr, conn->pkt_buf + 1U, rlen - 1U);
            if (ssh_get_cstr_copy(&gr, gn, sizeof(gn)) && ssh_get_bool(&gr, &wr) && wr) {
                uint8_t rf = SSH_MSG_REQUEST_FAILURE;

                (void)ssh_conn_send_packet(conn, &rf, 1U, 2000);
            }
            continue;
        }
        if (conn->pkt_buf[0] != SSH_MSG_CHANNEL_OPEN_CONFIRMATION) {
            sftp_cli_close(sc);
            return NULL;
        }
        struct ssh_buf rb;
        uint32_t rcpt = 0U;

        ssh_rbuf_init(&rb, conn->pkt_buf + 1U, rlen - 1U);
        if (!ssh_get_u32(&rb, &rcpt) || rcpt != 0U
            || !ssh_get_u32(&rb, &sc->peer_chan)
            || !ssh_get_u32(&rb, &sc->peer_win)
            || !ssh_get_u32(&rb, &sc->peer_max_pkt)) {
            sftp_cli_close(sc);
            return NULL;
        }
        sc->closed = false;
        opened = true;
    }

    /* 2. Request "subsystem" "sftp" */
    ssh_wbuf_init(&wb, sc->out_pkt, 64U);
    ssh_put_u8(&wb, SSH_MSG_CHANNEL_REQUEST);
    ssh_put_u32(&wb, sc->peer_chan);
    ssh_put_cstr(&wb, "subsystem");
    ssh_put_bool(&wb, true);
    ssh_put_cstr(&wb, "sftp");
    if (wb.err || !ssh_conn_send_packet(conn, sc->out_pkt, wb.len, sc->timeout_ms)) {
        sftp_cli_close(sc);
        return NULL;
    }
    for (;;) {
        size_t rlen = 0U;

        if (!ssh_conn_recv_packet(conn, &rlen, sc->timeout_ms) || rlen < 1U) {
            sftp_cli_close(sc);
            return NULL;
        }
        uint8_t mt = conn->pkt_buf[0];

        if (mt == SSH_MSG_GLOBAL_REQUEST) {
            struct ssh_buf gr;
            char gn[64];
            bool wr = false;

            ssh_rbuf_init(&gr, conn->pkt_buf + 1U, rlen - 1U);
            if (ssh_get_cstr_copy(&gr, gn, sizeof(gn)) && ssh_get_bool(&gr, &wr) && wr) {
                uint8_t rf = SSH_MSG_REQUEST_FAILURE;

                (void)ssh_conn_send_packet(conn, &rf, 1U, 2000);
            }
            continue;
        }
        if (mt == SSH_MSG_CHANNEL_WINDOW_ADJUST) {
            struct ssh_buf rb;
            uint32_t rcpt = 0U, adj = 0U;

            ssh_rbuf_init(&rb, conn->pkt_buf + 1U, rlen - 1U);
            if (ssh_get_u32(&rb, &rcpt) && ssh_get_u32(&rb, &adj) && rcpt == 0U) {
                if (adj > UINT32_MAX - sc->peer_win) sc->peer_win = UINT32_MAX;
                else sc->peer_win += adj;
            }
            continue;
        }
        if (mt == SSH_MSG_CHANNEL_SUCCESS) {
            break;
        }
        (void)fprintf(stderr, "%s: remote sftp subsystem request failed\n", prog);
        sftp_cli_close(sc);
        return NULL;
    }

    /* 3. SFTP INIT / VERSION handshake */
    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, 16U);
    ssh_put_u8(&wb, SSH_FXP_INIT);
    ssh_put_u32(&wb, SFTP_VERSION);
    uint8_t rtype = 0U;
    size_t rlen = 0U;
    uint32_t sver = 0U;

    if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rtype, &rlen)
        || rtype != SSH_FXP_VERSION) {
        (void)fprintf(stderr, "%s: SFTP version handshake failed\n", prog);
        sftp_cli_close(sc);
        return NULL;
    }
    struct ssh_buf rb;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rlen - 1U);
    if (!ssh_get_u32(&rb, &sver) || sver != SFTP_VERSION) {
        sftp_cli_close(sc);
        return NULL;
    }
    (void)snprintf(sc->cwd, sizeof(sc->cwd), "/");
    return sc;
}

/* ==================== SFTP v3 Client RPCs ==================== */

static bool sftp_rpc_status(struct sftp_cli *sc, uint32_t expect_id, uint32_t *code_out)
{
    uint8_t rt = 0U;
    size_t rl = 0U;
    uint32_t rid = 0U, code = SSH_FX_FAILURE;

    if (!sftp_recv_pkt(sc, &rt, &rl) || rt != SSH_FXP_STATUS) return false;
    struct ssh_buf rb;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
    if (!ssh_get_u32(&rb, &rid) || rid != expect_id || !ssh_get_u32(&rb, &code)) return false;
    if (code_out != NULL) *code_out = code;
    return true;
}

static bool sftp_rpc_realpath(struct sftp_cli *sc, const char *path, char *out, size_t cap)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_REALPATH);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    uint8_t rt = 0U;
    size_t rl = 0U;

    if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl) || rt != SSH_FXP_NAME) {
        return false;
    }
    struct ssh_buf rb;
    uint32_t rid = 0U, cnt = 0U;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
    return ssh_get_u32(&rb, &rid) && rid == id
        && ssh_get_u32(&rb, &cnt) && cnt >= 1U
        && ssh_get_cstr_copy(&rb, out, cap);
}

static bool sftp_rpc_stat(struct sftp_cli *sc, const char *path, bool follow, struct sftp_attrs *a_out)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, follow ? SSH_FXP_STAT : SSH_FXP_LSTAT);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    uint8_t rt = 0U;
    size_t rl = 0U;

    if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl) || rt != SSH_FXP_ATTRS) {
        return false;
    }
    struct ssh_buf rb;
    uint32_t rid = 0U;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
    return ssh_get_u32(&rb, &rid) && rid == id && sftp_decode_attrs(&rb, a_out);
}

static bool sftp_rpc_open(
    struct sftp_cli *sc,
    const char *path,
    uint32_t pflags,
    const struct sftp_attrs *a,
    uint8_t h_out[64],
    size_t *hlen_out
)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    struct sftp_attrs empty;

    memset(&empty, 0, sizeof(empty));
    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_OPEN);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    ssh_put_u32(&wb, pflags);
    sftp_encode_attrs(&wb, a != NULL ? a : &empty);
    uint8_t rt = 0U;
    size_t rl = 0U;

    if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl) || rt != SSH_FXP_HANDLE) {
        return false;
    }
    struct ssh_buf rb;
    uint32_t rid = 0U;
    const uint8_t *hp = NULL;
    size_t hl = 0U;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
    if (!ssh_get_u32(&rb, &rid) || rid != id || !ssh_get_str(&rb, &hp, &hl) || hl == 0U || hl > 64U) {
        return false;
    }
    memcpy(h_out, hp, hl);
    *hlen_out = hl;
    return true;
}

static bool sftp_rpc_opendir(struct sftp_cli *sc, const char *path, uint8_t h_out[64], size_t *hlen_out)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_OPENDIR);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    uint8_t rt = 0U;
    size_t rl = 0U;

    if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl) || rt != SSH_FXP_HANDLE) {
        return false;
    }
    struct ssh_buf rb;
    uint32_t rid = 0U;
    const uint8_t *hp = NULL;
    size_t hl = 0U;

    ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
    if (!ssh_get_u32(&rb, &rid) || rid != id || !ssh_get_str(&rb, &hp, &hl) || hl == 0U || hl > 64U) {
        return false;
    }
    memcpy(h_out, hp, hl);
    *hlen_out = hl;
    return true;
}

static bool sftp_rpc_close(struct sftp_cli *sc, const uint8_t *h, size_t hlen)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    uint32_t code = SSH_FX_FAILURE;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_CLOSE);
    ssh_put_u32(&wb, id);
    ssh_put_str(&wb, h, hlen);
    return !wb.err && sftp_send_pkt(sc, wb.len) && sftp_rpc_status(sc, id, &code) && code == SSH_FX_OK;
}

static bool sftp_rpc_mkdir(struct sftp_cli *sc, const char *path, mode_t mode)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    struct sftp_attrs a;
    uint32_t code = SSH_FX_FAILURE;

    memset(&a, 0, sizeof(a));
    a.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
    a.perm = (uint32_t)(mode & 0777U);
    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_MKDIR);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    sftp_encode_attrs(&wb, &a);
    return !wb.err && sftp_send_pkt(sc, wb.len) && sftp_rpc_status(sc, id, &code) && code == SSH_FX_OK;
}

static bool sftp_rpc_simple_path(struct sftp_cli *sc, uint8_t op, const char *path)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    uint32_t code = SSH_FX_FAILURE;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, op);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    return !wb.err && sftp_send_pkt(sc, wb.len) && sftp_rpc_status(sc, id, &code) && code == SSH_FX_OK;
}

static bool sftp_rpc_rename(struct sftp_cli *sc, const char *oldp, const char *newp)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    uint32_t code = SSH_FX_FAILURE;

    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_RENAME);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, oldp);
    ssh_put_cstr(&wb, newp);
    return !wb.err && sftp_send_pkt(sc, wb.len) && sftp_rpc_status(sc, id, &code) && code == SSH_FX_OK;
}

static bool sftp_rpc_chmod(struct sftp_cli *sc, const char *path, mode_t mode)
{
    uint32_t id = ++sc->next_id;
    struct ssh_buf wb;
    struct sftp_attrs a;
    uint32_t code = SSH_FX_FAILURE;

    memset(&a, 0, sizeof(a));
    a.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
    a.perm = (uint32_t)(mode & 07777U);
    ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
    ssh_put_u8(&wb, SSH_FXP_SETSTAT);
    ssh_put_u32(&wb, id);
    ssh_put_cstr(&wb, path);
    sftp_encode_attrs(&wb, &a);
    return !wb.err && sftp_send_pkt(sc, wb.len) && sftp_rpc_status(sc, id, &code) && code == SSH_FX_OK;
}

static bool write_all_local(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);

        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static __attribute__((noinline)) bool sftp_put_file(
    struct sftp_cli *sc,
    const char *local_path,
    const char *remote_path,
    bool preserve_mode
)
{
    int lfd = open(local_path, O_RDONLY);

    if (lfd < 0) {
        (void)fprintf(stderr, "sftp: cannot open local '%s': %s\n", local_path, strerror(errno));
        return false;
    }
    struct stat st;

    if (fstat(lfd, &st) != 0 || S_ISDIR(st.st_mode)) {
        (void)close(lfd);
        (void)fprintf(stderr, "sftp: '%s' is not a regular file\n", local_path);
        return false;
    }
    struct sftp_attrs a;

    memset(&a, 0, sizeof(a));
    a.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
    a.perm = (uint32_t)(st.st_mode & 0777U);
    uint8_t h[64];
    size_t hl = 0U;

    if (!sftp_rpc_open(sc, remote_path, SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, &a, h, &hl)) {
        (void)close(lfd);
        (void)fprintf(stderr, "sftp: cannot open remote '%s'\n", remote_path);
        return false;
    }

    uint64_t off = 0U;
    bool ok = true;

    for (;;) {
        ssize_t n = read(lfd, sc->io_buf, SFTP_CLIENT_CHUNK);

        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) break;
        uint32_t id = ++sc->next_id;
        struct ssh_buf wb;
        uint32_t code = SSH_FX_FAILURE;

        ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_WRITE);
        ssh_put_u32(&wb, id);
        ssh_put_str(&wb, h, hl);
        sftp_put_u64(&wb, off);
        ssh_put_str(&wb, sc->io_buf, (size_t)n);
        if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_rpc_status(sc, id, &code) || code != SSH_FX_OK) {
            ok = false;
            break;
        }
        off += (uint64_t)n;
    }
    (void)close(lfd);
    if (!sftp_rpc_close(sc, h, hl)) ok = false;
    if (ok && preserve_mode && !sftp_rpc_chmod(sc, remote_path, st.st_mode & 0777U)) {
        ok = false;
    }
    return ok;
}

static __attribute__((noinline)) bool sftp_get_file(
    struct sftp_cli *sc,
    const char *remote_path,
    const char *local_path,
    bool preserve_mode
)
{
    struct sftp_attrs st_a;
    bool have_st = sftp_rpc_stat(sc, remote_path, true, &st_a);

    if (have_st && (st_a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U && S_ISDIR((mode_t)st_a.perm)) {
        (void)fprintf(stderr, "sftp: remote '%s' is a directory\n", remote_path);
        return false;
    }
    uint8_t h[64];
    size_t hl = 0U;

    if (!sftp_rpc_open(sc, remote_path, SSH_FXF_READ, NULL, h, &hl)) {
        (void)fprintf(stderr, "sftp: cannot open remote '%s'\n", remote_path);
        return false;
    }
    mode_t lmode = (have_st && (st_a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U)
        ? (mode_t)(st_a.perm & 0777U) : (mode_t)0644;
    int lfd = open(local_path, O_WRONLY | O_CREAT | O_TRUNC, lmode);

    if (lfd < 0) {
        (void)sftp_rpc_close(sc, h, hl);
        (void)fprintf(stderr, "sftp: cannot open local '%s': %s\n", local_path, strerror(errno));
        return false;
    }

    uint64_t off = 0U;
    bool ok = true;

    for (;;) {
        uint32_t id = ++sc->next_id;
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_READ);
        ssh_put_u32(&wb, id);
        ssh_put_str(&wb, h, hl);
        sftp_put_u64(&wb, off);
        ssh_put_u32(&wb, SFTP_CLIENT_CHUNK);
        uint8_t rt = 0U;
        size_t rl = 0U;

        if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl)) {
            ok = false;
            break;
        }
        struct ssh_buf rb;
        uint32_t rid = 0U;

        ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
        if (!ssh_get_u32(&rb, &rid) || rid != id) {
            ok = false;
            break;
        }
        if (rt == SSH_FXP_STATUS) {
            uint32_t code = SSH_FX_FAILURE;

            if (!ssh_get_u32(&rb, &code) || code != SSH_FX_EOF) {
                ok = false;
            }
            break;
        }
        if (rt != SSH_FXP_DATA) {
            ok = false;
            break;
        }
        const uint8_t *dp = NULL;
        size_t dl = 0U;

        if (!ssh_get_str(&rb, &dp, &dl) || dl == 0U || !write_all_local(lfd, dp, dl)) {
            ok = false;
            break;
        }
        off += (uint64_t)dl;
    }
    if (ok && preserve_mode && have_st && (st_a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U) {
        if (fchmod(lfd, (mode_t)(st_a.perm & 0777U)) != 0) ok = false;
    }
    if (close(lfd) != 0) ok = false;
    if (!sftp_rpc_close(sc, h, hl)) ok = false;
    return ok;
}

static __attribute__((noinline)) bool sftp_put_recursive(
    struct sftp_cli *sc,
    const char *local_path,
    const char *remote_path,
    bool preserve_mode,
    int depth
)
{
    if (depth > SFTP_MAX_RECURSION) return false;
    struct stat st;

    if (stat(local_path, &st) != 0) return false;
    if (!S_ISDIR(st.st_mode)) {
        return sftp_put_file(sc, local_path, remote_path, preserve_mode);
    }
    struct sftp_attrs ra;
    mode_t src_mode = st.st_mode & 0777U;
    mode_t create_mode = preserve_mode ? (src_mode | 0700U) : (mode_t)0755;

    if (sftp_rpc_stat(sc, remote_path, true, &ra)) {
        if ((ra.flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0U || !S_ISDIR((mode_t)ra.perm)) {
            (void)fprintf(stderr, "scp: remote target '%s' exists and is not a directory\n", remote_path);
            return false;
        }
    } else if (!sftp_rpc_mkdir(sc, remote_path, create_mode)) {
        return false;
    }
    DIR *dp = opendir(local_path);

    if (dp == NULL) return false;
    char *lchild = (char *)malloc(512U);
    char *rchild = (char *)malloc(512U);

    if (lchild == NULL || rchild == NULL) {
        free(lchild); free(rchild);
        (void)closedir(dp);
        return false;
    }
    bool ok = true;
    struct dirent *de;

    while (ok && (de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        int ln = snprintf(lchild, 512U, "%s/%s", local_path, de->d_name);
        int rn = snprintf(rchild, 512U, "%s/%s", remote_path, de->d_name);

        if (ln < 0 || ln >= 512 || rn < 0 || rn >= 512) {
            ok = false;
            break;
        }
        ok = sftp_put_recursive(sc, lchild, rchild, preserve_mode, depth + 1);
    }
    free(lchild);
    free(rchild);
    (void)closedir(dp);
    /* Apply final directory permissions after populating so read-only (0555) dirs succeed. */
    if (ok && preserve_mode && !sftp_rpc_chmod(sc, remote_path, src_mode)) {
        ok = false;
    }
    return ok;
}

struct sftp_dir_item {
    char name[256];
    bool is_dir;
};

static void print_sanitized_line(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        (void)putchar((*p >= 0x20U && *p < 0x7fU) ? (int)*p : '?');
    }
    (void)putchar('\n');
}

static __attribute__((noinline)) bool sftp_list_dir_items(
    struct sftp_cli *sc,
    const char *remote_dir,
    struct sftp_dir_item **items_out,
    size_t *count_out,
    bool print_ls
)
{
    uint8_t h[64];
    size_t hl = 0U;

    if (!sftp_rpc_opendir(sc, remote_dir, h, &hl)) {
        return false;
    }
    char *fname = (char *)malloc(256U);
    char *lname = (char *)malloc(512U);
    struct sftp_dir_item *items = NULL;
    size_t count = 0U, cap = 0U;
    bool ok = (fname != NULL && lname != NULL);

    while (ok) {
        uint32_t id = ++sc->next_id;
        struct ssh_buf wb;

        ssh_wbuf_init(&wb, sc->tx_sftp + 4U, SFTP_MAX_PACKET);
        ssh_put_u8(&wb, SSH_FXP_READDIR);
        ssh_put_u32(&wb, id);
        ssh_put_str(&wb, h, hl);
        uint8_t rt = 0U;
        size_t rl = 0U;

        if (wb.err || !sftp_send_pkt(sc, wb.len) || !sftp_recv_pkt(sc, &rt, &rl)) {
            ok = false;
            break;
        }
        struct ssh_buf rb;
        uint32_t rid = 0U;

        ssh_rbuf_init(&rb, sc->rx_sftp + 1U, rl - 1U);
        if (!ssh_get_u32(&rb, &rid) || rid != id) {
            ok = false;
            break;
        }
        if (rt == SSH_FXP_STATUS) {
            uint32_t code = SSH_FX_FAILURE;

            if (!ssh_get_u32(&rb, &code) || code != SSH_FX_EOF) ok = false;
            break;
        }
        if (rt != SSH_FXP_NAME) {
            ok = false;
            break;
        }
        uint32_t n = 0U;

        if (!ssh_get_u32(&rb, &n) || n > 1024U) {
            ok = false;
            break;
        }
        for (uint32_t i = 0U; i < n; ++i) {
            struct sftp_attrs a;

            if (!ssh_get_cstr_copy(&rb, fname, 256U)
                || !ssh_get_cstr_copy(&rb, lname, 512U)
                || !sftp_decode_attrs(&rb, &a)) {
                ok = false;
                break;
            }
            if (print_ls) {
                print_sanitized_line(lname);
            }
            if (items_out != NULL) {
                if (strcmp(fname, ".") == 0 || strcmp(fname, "..") == 0) continue;
                /* CVE-2019-6111 mitigation: reject path traversal or '/' in remote filenames */
                if (!sftp_remote_name_is_safe(fname)) {
                    ok = false;
                    break;
                }
                if (count >= cap) {
                    size_t ncap = (cap == 0U) ? 32U : cap * 2U;

                    if (ncap > 2048U) { ok = false; break; }
                    struct sftp_dir_item *ni = (struct sftp_dir_item *)realloc(items, ncap * sizeof(*ni));

                    if (ni == NULL) { ok = false; break; }
                    items = ni;
                    cap = ncap;
                }
                (void)snprintf(items[count].name, sizeof(items[count].name), "%s", fname);
                items[count].is_dir = ((a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U)
                    && S_ISDIR((mode_t)a.perm);
                ++count;
            }
        }
        if (!ok) break;
    }
    free(fname);
    free(lname);
    if (!sftp_rpc_close(sc, h, hl)) ok = false;
    if (!ok) {
        free(items);
        return false;
    }
    if (items_out != NULL) {
        *items_out = items;
        *count_out = count;
    }
    return true;
}

static __attribute__((noinline)) bool sftp_get_recursive(
    struct sftp_cli *sc,
    const char *remote_path,
    const char *local_path,
    bool preserve_mode,
    int depth
)
{
    if (depth > SFTP_MAX_RECURSION) return false;
    struct sftp_attrs ra;

    if (!sftp_rpc_stat(sc, remote_path, true, &ra)) return false;
    if ((ra.flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0U || !S_ISDIR((mode_t)ra.perm)) {
        return sftp_get_file(sc, remote_path, local_path, preserve_mode);
    }
    mode_t dmode = (mode_t)(ra.perm & 0777U);
    mode_t create_mode = preserve_mode ? (dmode | 0700U) : (mode_t)0755;

    if (mkdir(local_path, create_mode) != 0) {
        struct stat lst;

        if (errno != EEXIST || lstat(local_path, &lst) != 0 || !S_ISDIR(lst.st_mode)) {
            return false;
        }
    }
    struct sftp_dir_item *items = NULL;
    size_t count = 0U;

    if (!sftp_list_dir_items(sc, remote_path, &items, &count, false)) {
        return false;
    }
    char *rchild = (char *)malloc(512U);
    char *lchild = (char *)malloc(512U);
    bool ok = (rchild != NULL && lchild != NULL);

    for (size_t i = 0U; ok && i < count; ++i) {
        int rn = snprintf(rchild, 512U, "%s/%s", remote_path, items[i].name);
        int ln = snprintf(lchild, 512U, "%s/%s", local_path, items[i].name);

        if (rn < 0 || rn >= 512 || ln < 0 || ln >= 512) {
            ok = false;
            break;
        }
        ok = sftp_get_recursive(sc, rchild, lchild, preserve_mode, depth + 1);
    }
    free(rchild);
    free(lchild);
    free(items);
    if (ok && preserve_mode && dmode != 0U && chmod(local_path, dmode) != 0) {
        ok = false;
    }
    return ok;
}

/* ==================== /bin/sftp CLI ==================== */

static bool resolve_remote_path(const struct sftp_cli *sc, const char *arg, char *out, size_t cap)
{
    int n;

    if (arg == NULL || arg[0] == '\0') {
        n = snprintf(out, cap, "%s", sc->cwd);
    } else if (arg[0] == '/') {
        n = snprintf(out, cap, "%s", arg);
    } else if (strcmp(sc->cwd, "/") == 0) {
        n = snprintf(out, cap, "/%s", arg);
    } else {
        n = snprintf(out, cap, "%s/%s", sc->cwd, arg);
    }
    return n >= 0 && (size_t)n < cap;
}

static bool path_base_copy(const char *p, char *out, size_t cap)
{
    if (p == NULL || p[0] == '\0' || cap < 2U) return false;
    size_t end = strlen(p);

    while (end > 1U && p[end - 1U] == '/') {
        --end;
    }
    size_t start = end;

    while (start > 0U && p[start - 1U] != '/') {
        --start;
    }
    size_t blen = end - start;

    if (blen == 0U || blen >= cap) return false;
    memcpy(out, p + start, blen);
    out[blen] = '\0';
    return true;
}

static size_t split_tokens(char *line, char *toks[8])
{
    size_t n = 0U;
    char *p = line;

    while (*p != '\0' && n < 8U) {
        while (*p != '\0' && isspace((unsigned char)*p)) ++p;
        if (*p == '\0' || *p == '#') break;
        if (*p == '"' || *p == '\'') {
            char q = *p++;

            toks[n++] = p;
            while (*p != '\0' && *p != q) ++p;
            if (*p != '\0') *p++ = '\0';
        } else {
            toks[n++] = p;
            while (*p != '\0' && !isspace((unsigned char)*p)) ++p;
            if (*p != '\0') *p++ = '\0';
        }
    }
    return n;
}

static __attribute__((noinline)) bool sftp_exec_command(
    struct sftp_cli *sc,
    char *line,
    bool *exit_out
)
{
    char *toks[8];
    size_t nt = split_tokens(line, toks);

    if (nt == 0U) return true;
    const char *cmd = toks[0];
    char *p1 = (char *)malloc(512U);
    char *p2 = (char *)malloc(512U);
    bool ok = true;

    if (p1 == NULL || p2 == NULL) {
        free(p1); free(p2);
        return false;
    }
    if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0 || strcmp(cmd, "bye") == 0) {
        *exit_out = true;
    } else if (strcmp(cmd, "pwd") == 0) {
        (void)printf("Remote working directory: %s\n", sc->cwd);
    } else if (strcmp(cmd, "lpwd") == 0) {
        if (getcwd(p1, 512U) != NULL) (void)printf("Local working directory: %s\n", p1);
        else ok = false;
    } else if (strcmp(cmd, "cd") == 0 && nt >= 2U) {
        struct sftp_attrs a;

        if (resolve_remote_path(sc, toks[1], p1, 512U)
            && sftp_rpc_realpath(sc, p1, p2, 512U) && sftp_rpc_stat(sc, p2, true, &a)
            && (a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U && S_ISDIR((mode_t)a.perm)) {
            (void)snprintf(sc->cwd, sizeof(sc->cwd), "%s", p2);
        } else {
            (void)fprintf(stderr, "sftp: cd '%s' failed\n", toks[1]);
            ok = false;
        }
    } else if (strcmp(cmd, "lcd") == 0 && nt >= 2U) {
        if (chdir(toks[1]) != 0) {
            (void)fprintf(stderr, "sftp: lcd '%s' failed: %s\n", toks[1], strerror(errno));
            ok = false;
        }
    } else if (strcmp(cmd, "ls") == 0) {
        if (!resolve_remote_path(sc, nt >= 2U ? toks[1] : "", p1, 512U)
            || !sftp_list_dir_items(sc, p1, NULL, NULL, true)) {
            (void)fprintf(stderr, "sftp: ls failed\n");
            ok = false;
        }
    } else if (strcmp(cmd, "stat") == 0 && nt >= 2U) {
        struct sftp_attrs a;

        if (resolve_remote_path(sc, toks[1], p1, 512U) && sftp_rpc_stat(sc, p1, true, &a)) {
            (void)printf("size=%llu mode=%04o uid=%u gid=%u\n",
                (unsigned long long)a.size, (unsigned)(a.perm & 07777U),
                (unsigned)a.uid, (unsigned)a.gid);
        } else {
            ok = false;
        }
    } else if (strcmp(cmd, "mkdir") == 0 && nt >= 2U) {
        ok = resolve_remote_path(sc, toks[1], p1, 512U) && sftp_rpc_mkdir(sc, p1, 0755);
    } else if (strcmp(cmd, "rmdir") == 0 && nt >= 2U) {
        ok = resolve_remote_path(sc, toks[1], p1, 512U) && sftp_rpc_simple_path(sc, SSH_FXP_RMDIR, p1);
    } else if (strcmp(cmd, "rm") == 0 && nt >= 2U) {
        ok = resolve_remote_path(sc, toks[1], p1, 512U) && sftp_rpc_simple_path(sc, SSH_FXP_REMOVE, p1);
    } else if (strcmp(cmd, "rename") == 0 && nt >= 3U) {
        ok = resolve_remote_path(sc, toks[1], p1, 512U)
            && resolve_remote_path(sc, toks[2], p2, 512U)
            && sftp_rpc_rename(sc, p1, p2);
    } else if (strcmp(cmd, "chmod") == 0 && nt >= 3U) {
        char *end = NULL;
        unsigned long m = strtoul(toks[1], &end, 8);

        if (end == toks[1] || *end != '\0' || m > 07777UL) {
            ok = false;
        } else {
            ok = resolve_remote_path(sc, toks[2], p1, 512U) && sftp_rpc_chmod(sc, p1, (mode_t)m);
        }
    } else if (strcmp(cmd, "put") == 0 && nt >= 2U) {
        size_t idx = 1U;
        bool pres = false;

        if (strcmp(toks[idx], "-p") == 0 && idx + 1U < nt) { pres = true; ++idx; }
        const char *lsrc = toks[idx];
        const char *rdst = NULL;

        if (idx + 1U < nt) {
            rdst = toks[idx + 1U];
        } else if (path_base_copy(lsrc, p2, 512U)) {
            rdst = p2;
        }
        ok = (rdst != NULL) && resolve_remote_path(sc, rdst, p1, 512U)
            && sftp_put_file(sc, lsrc, p1, pres);
    } else if (strcmp(cmd, "get") == 0 && nt >= 2U) {
        size_t idx = 1U;
        bool pres = false;

        if (strcmp(toks[idx], "-p") == 0 && idx + 1U < nt) { pres = true; ++idx; }
        const char *rsrc = toks[idx];
        const char *ldst = NULL;

        if (idx + 1U < nt) {
            ldst = toks[idx + 1U];
        } else if (path_base_copy(rsrc, p2, 512U) && sftp_remote_name_is_safe(p2)) {
            ldst = p2;
        }
        ok = (ldst != NULL) && resolve_remote_path(sc, rsrc, p1, 512U)
            && sftp_get_file(sc, p1, ldst, pres);
    } else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        (void)printf("commands: pwd lpwd cd lcd ls stat mkdir rmdir rm rename chmod get put exit\n");
    } else {
        (void)fprintf(stderr, "sftp: unknown or incomplete command '%s'\n", cmd);
        ok = false;
    }
    (void)fflush(stdout);
    free(p1);
    free(p2);
    return ok;
}

int ssh_cmd_sftp(int argc, char **argv)
{
    struct ssh_client_opts o;
    const char *batchfile = NULL;
    int pos_idx = argc;

    ssh_client_opts_init(&o);
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) { pos_idx = i + 1; break; }
        if (argv[i][0] != '-' || argv[i][1] == '\0') { pos_idx = i; break; }
        if (strcmp(argv[i], "-4") == 0) o.family = AF_INET;
        else if (strcmp(argv[i], "-6") == 0) o.family = AF_INET6;
        else if (strcmp(argv[i], "-q") == 0) o.quiet = true;
        else if (strcmp(argv[i], "-v") == 0) o.verbose = true;
        else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            if (!sftp_parse_u32(argv[++i], &o.port) || o.port == 0U || o.port > 65535U) {
                (void)fprintf(stderr, "sftp: invalid port\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            o.keyfile = argv[++i];
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            batchfile = argv[++i];
            o.batch_mode = true;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            if (!ssh_client_parse_opt_o("sftp", argv[++i], &o)) return 1;
        } else {
            (void)fprintf(stderr, "usage: sftp [-46qv] [-P port] [-i key] [-b batch] [-o Opt=Val] [user@]host\n");
            return 1;
        }
    }
    if (pos_idx >= argc) {
        (void)fprintf(stderr, "usage: sftp [-46qv] [-P port] [-i key] [-b batch] [-o Opt=Val] [user@]host\n");
        return 1;
    }

    FILE *in_fp = stdin;
    bool close_fp = false;

    if (batchfile != NULL && strcmp(batchfile, "-") != 0) {
        in_fp = fopen(batchfile, "r");
        if (in_fp == NULL) {
            (void)fprintf(stderr, "sftp: cannot open batchfile '%s'\n", batchfile);
            return 1;
        }
        close_fp = true;
    }

    struct sigaction old_pipe, ign_pipe;
    bool pipe_saved = false;

    memset(&ign_pipe, 0, sizeof(ign_pipe));
    ign_pipe.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign_pipe.sa_mask);
    pipe_saved = (sigaction(SIGPIPE, &ign_pipe, &old_pipe) == 0);

    struct sftp_cli *sc = sftp_cli_open("sftp", &o, argv[pos_idx]);

    if (sc == NULL) {
        if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
        if (close_fp) (void)fclose(in_fp);
        return 1;
    }
    (void)sftp_rpc_realpath(sc, ".", sc->cwd, sizeof(sc->cwd));

    char *line = (char *)malloc(1024U);
    int rc = (line != NULL) ? 0 : 1;
    bool done = false;
    bool interactive = (batchfile == NULL && isatty(STDIN_FILENO));

    while (line != NULL && !done) {
        if (interactive) {
            (void)fprintf(stdout, "sftp> ");
            (void)fflush(stdout);
        }
        if (fgets(line, 1024, in_fp) == NULL) break;
        if (!sftp_exec_command(sc, line, &done)) {
            rc = 1;
            if (batchfile != NULL) break;
        }
    }
    free(line);
    sftp_cli_close(sc);
    if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
    if (close_fp) (void)fclose(in_fp);
    return rc;
}

/* ==================== /bin/scp CLI (over SFTP v3) ==================== */

/* Returns true if spec is remote ([user@]host:path or [user@][ipv6]:path) */
static bool scp_split_remote(
    const char *spec,
    char *user_host_out,
    size_t uh_cap,
    char *rpath_out,
    size_t rp_cap
)
{
    if (spec == NULL || spec[0] == '\0') return false;
    const char *col = NULL;
    const char *lb = strchr(spec, '[');

    if (lb != NULL) {
        bool slash_before = false;

        for (const char *p = spec; p < lb; ++p) {
            if (*p == '/') { slash_before = true; break; }
        }
        if (!slash_before && (lb == spec || lb[-1] == '@')) {
            const char *rb = strchr(lb + 1, ']');

            if (rb != NULL && rb[1] == ':') {
                col = rb + 1;
            }
        } else {
            lb = NULL;
        }
    }
    if (col == NULL) {
        for (const char *p = spec; *p != '\0'; ++p) {
            if (*p == '/') return false; /* local path containing ':' after '/' */
            if (*p == ':') { col = p; break; }
        }
    }
    if (col == NULL || col == spec) return false;
    size_t uhl = (size_t)(col - spec);

    if (uhl >= uh_cap) return false;
    /* Strip brackets around IPv6 literal for connect_tcp */
    if (lb != NULL && lb < col && col[-1] == ']') {
        size_t pre = (size_t)(lb - spec);
        size_t mid = (size_t)((col - 1) - (lb + 1));

        if (pre + mid >= uh_cap) return false;
        if (pre > 0U) memcpy(user_host_out, spec, pre);
        if (mid > 0U) memcpy(user_host_out + pre, lb + 1, mid);
        user_host_out[pre + mid] = '\0';
    } else {
        memcpy(user_host_out, spec, uhl);
        user_host_out[uhl] = '\0';
    }
    int rn = snprintf(rpath_out, rp_cap, "%s", col[1] != '\0' ? (col + 1) : ".");

    return rn >= 0 && (size_t)rn < rp_cap;
}

int ssh_cmd_scp(int argc, char **argv)
{
    struct ssh_client_opts o;
    bool recursive = false;
    bool preserve = false;
    int pos_idx = argc;

    ssh_client_opts_init(&o);
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) { pos_idx = i + 1; break; }
        if (argv[i][0] != '-' || argv[i][1] == '\0') { pos_idx = i; break; }
        if (strcmp(argv[i], "-4") == 0) o.family = AF_INET;
        else if (strcmp(argv[i], "-6") == 0) o.family = AF_INET6;
        else if (strcmp(argv[i], "-r") == 0) recursive = true;
        else if (strcmp(argv[i], "-p") == 0) preserve = true;
        else if (strcmp(argv[i], "-q") == 0) o.quiet = true;
        else if (strcmp(argv[i], "-v") == 0) o.verbose = true;
        else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            if (!sftp_parse_u32(argv[++i], &o.port) || o.port == 0U || o.port > 65535U) {
                (void)fprintf(stderr, "scp: invalid port\n");
                return 1;
            }
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            o.keyfile = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            if (!ssh_client_parse_opt_o("scp", argv[++i], &o)) return 1;
        } else {
            (void)fprintf(stderr, "usage: scp [-46rpqv] [-P port] [-i key] [-o Opt=Val] source ... target\n");
            return 1;
        }
    }
    int npos = argc - pos_idx;

    if (npos < 2) {
        (void)fprintf(stderr, "usage: scp [-46rpqv] [-P port] [-i key] [-o Opt=Val] source ... target\n");
        return 1;
    }

    const char *dst = argv[argc - 1];
    char *uh = (char *)malloc(256U);
    char *rpath = (char *)malloc(512U);
    char *tmp_path = (char *)malloc(512U);
    char *base_buf = (char *)malloc(256U);

    if (uh == NULL || rpath == NULL || tmp_path == NULL || base_buf == NULL) {
        free(uh); free(rpath); free(tmp_path); free(base_buf);
        return 1;
    }
    bool dst_remote = scp_split_remote(dst, uh, 256U, rpath, 512U);

    struct sigaction old_pipe, ign_pipe;
    bool pipe_saved = false;

    memset(&ign_pipe, 0, sizeof(ign_pipe));
    ign_pipe.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign_pipe.sa_mask);
    pipe_saved = (sigaction(SIGPIPE, &ign_pipe, &old_pipe) == 0);

    int rc = 1;

    if (dst_remote) {
        /* Reject remote-to-remote copies explicitly before connecting. */
        for (int i = pos_idx; i < argc - 1; ++i) {
            if (scp_split_remote(argv[i], base_buf, 256U, tmp_path, 512U)) {
                (void)fprintf(stderr, "scp: remote-to-remote copy not supported\n");
                goto done;
            }
        }
        /* Local -> Remote upload */
        struct sftp_cli *sc = sftp_cli_open("scp", &o, uh);

        if (sc == NULL) goto done;
        (void)sftp_rpc_realpath(sc, ".", sc->cwd, sizeof(sc->cwd));
        struct sftp_attrs da;
        bool dst_is_dir = sftp_rpc_stat(sc, rpath, true, &da)
            && (da.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0U
            && S_ISDIR((mode_t)da.perm);

        if (npos > 2 && !dst_is_dir) {
            (void)fprintf(stderr, "scp: target '%s' is not a directory\n", rpath);
            sftp_cli_close(sc);
            goto done;
        }
        bool ok = true;

        for (int i = pos_idx; ok && i < argc - 1; ++i) {
            const char *src = argv[i];
            int pn;

            if (dst_is_dir) {
                if (!path_base_copy(src, base_buf, 256U)) { ok = false; break; }
                pn = snprintf(tmp_path, 512U, "%s/%s", rpath, base_buf);
            } else {
                pn = snprintf(tmp_path, 512U, "%s", rpath);
            }
            if (pn < 0 || pn >= 512) {
                (void)fprintf(stderr, "scp: destination path too long\n");
                ok = false;
                break;
            }
            if (recursive) {
                ok = sftp_put_recursive(sc, src, tmp_path, preserve, 0);
            } else {
                ok = sftp_put_file(sc, src, tmp_path, preserve);
            }
        }
        sftp_cli_close(sc);
        rc = ok ? 0 : 1;
    } else {
        /* Remote -> Local download */
        struct stat lst;
        bool dst_is_dir = (stat(dst, &lst) == 0 && S_ISDIR(lst.st_mode));

        if (npos > 2 && !dst_is_dir) {
            (void)fprintf(stderr, "scp: target '%s' is not a directory\n", dst);
            goto done;
        }
        bool ok = true;

        for (int i = pos_idx; ok && i < argc - 1; ++i) {
            if (!scp_split_remote(argv[i], uh, 256U, rpath, 512U)) {
                (void)fprintf(stderr, "scp: local-to-local copy not supported (use cp)\n");
                ok = false;
                break;
            }
            struct sftp_cli *sc = sftp_cli_open("scp", &o, uh);

            if (sc == NULL) {
                ok = false;
                break;
            }
            int pn;

            if (dst_is_dir) {
                if (!path_base_copy(rpath, base_buf, 256U) || !sftp_remote_name_is_safe(base_buf)) {
                    (void)fprintf(stderr, "scp: unsafe remote filename in '%s'\n", rpath);
                    ok = false;
                    pn = -1;
                } else {
                    pn = snprintf(tmp_path, 512U, "%s/%s", dst, base_buf);
                }
            } else {
                pn = snprintf(tmp_path, 512U, "%s", dst);
            }
            if (ok && (pn < 0 || pn >= 512)) {
                (void)fprintf(stderr, "scp: local path too long\n");
                ok = false;
            }
            if (ok) {
                ok = recursive
                    ? sftp_get_recursive(sc, rpath, tmp_path, preserve, 0)
                    : sftp_get_file(sc, rpath, tmp_path, preserve);
            }
            sftp_cli_close(sc);
        }
        rc = ok ? 0 : 1;
    }

done:
    if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
    free(uh);
    free(rpath);
    free(tmp_path);
    free(base_buf);
    return rc;
}
