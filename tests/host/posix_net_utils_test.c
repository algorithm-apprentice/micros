#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_core.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

static int run_applet_io(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *stdin_data,
    char *stdout_buf,
    size_t stdout_cap
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    int saved_in = dup(STDIN_FILENO);
    int saved_out = dup(STDOUT_FILENO);
    if (saved_in < 0 || saved_out < 0 || pipe(in_p) != 0 || pipe(out_p) != 0) {
        if (saved_in >= 0) close(saved_in);
        if (saved_out >= 0) close(saved_out);
        if (in_p[0] >= 0) { close(in_p[0]); close(in_p[1]); }
        if (out_p[0] >= 0) { close(out_p[0]); close(out_p[1]); }
        return -1;
    }
    if (stdin_data != NULL && stdin_data[0] != '\0') {
        size_t sl = strlen(stdin_data);
        ssize_t w = write(in_p[1], stdin_data, sl);
        (void)w;
    }
    close(in_p[1]);
    (void)fflush(stdout);
    (void)dup2(in_p[0], STDIN_FILENO);
    (void)dup2(out_p[1], STDOUT_FILENO);
    close(in_p[0]);
    close(out_p[1]);

    int rc = fn(argc, argv);
    (void)fflush(stdout);
    (void)dup2(saved_in, STDIN_FILENO);
    (void)dup2(saved_out, STDOUT_FILENO);
    close(saved_in);
    close(saved_out);

    size_t pos = 0U;
    if (stdout_buf != NULL && stdout_cap > 0U) {
        for (;;) {
            char tmp[256];
            ssize_t n = read(out_p[0], tmp, sizeof(tmp));
            if (n <= 0) break;
            for (ssize_t i = 0; i < n && pos + 1U < stdout_cap; ++i) {
                stdout_buf[pos++] = tmp[i];
            }
        }
        stdout_buf[pos] = '\0';
    }
    close(out_p[0]);
    return rc;
}

static int test_protocol_cores(void)
{
    /* 1. RFC 1071 checksum + ICMPv4 build & parse */
    uint8_t tx[32];
    const uint8_t payload[6] = "hello!";
    size_t elen = nu_icmp4_build_echo(tx, sizeof(tx), 0x1234U, 7U, payload, sizeof(payload));
    CHECK(elen == 14U && nu_checksum(tx, elen) == 0U);

    uint8_t ip4_pkt[40];
    memset(ip4_pkt, 0, sizeof(ip4_pkt));
    ip4_pkt[0] = 0x45U;
    ip4_pkt[2] = 0U;
    ip4_pkt[3] = (uint8_t)(20U + elen);
    ip4_pkt[8] = 64U;
    ip4_pkt[9] = 1U;
    memcpy(ip4_pkt + 20U, tx, elen);
    ip4_pkt[20U] = 0U; /* Echo Reply */
    ip4_pkt[22U] = 0U;
    ip4_pkt[23U] = 0U;
    uint16_t rcsm = nu_checksum(ip4_pkt + 20U, elen);
    ip4_pkt[22U] = (uint8_t)(rcsm >> 8);
    ip4_pkt[23U] = (uint8_t)(rcsm & 0xffU);

    int ttl = 0;
    size_t ilen = 0U;
    CHECK(nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 7U, &ttl, &ilen));
    CHECK(ttl == 64 && ilen == 14U);
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 8U, &ttl, &ilen));
    ip4_pkt[28U] ^= 1U; /* corrupt checksum */
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 7U, &ttl, &ilen));
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 19U, 0x1234U, 7U, &ttl, &ilen));

    /* 2. ICMPv6 build & parse */
    elen = nu_icmp6_build_echo(tx, sizeof(tx), 0xabcdU, 3U, payload, sizeof(payload));
    CHECK(elen == 14U && tx[0] == 128U);
    tx[0] = 129U;
    CHECK(nu_icmp6_parse_reply(tx, elen, 0xabcdU, 3U, &ilen) && ilen == 14U);
    CHECK(!nu_icmp6_parse_reply(tx, elen, 0xabcdU, 4U, &ilen));

    /* 3. URL parser */
    struct nu_url u;
    CHECK(nu_parse_url("http://peer.micros.test/hello?a=1#frag", &u));
    CHECK(strcmp(u.host, "peer.micros.test") == 0 && strcmp(u.port, "80") == 0
        && strcmp(u.path, "/hello?a=1") == 0 && !u.is_ipv6_lit);
    CHECK(nu_parse_url("HTTP://[fd00::2]:8080/v6", &u));
    CHECK(strcmp(u.host, "fd00::2") == 0 && strcmp(u.port, "8080") == 0
        && strcmp(u.path, "/v6") == 0 && u.is_ipv6_lit);
    CHECK(nu_parse_url("http://10.0.2.2", &u));
    CHECK(strcmp(u.host, "10.0.2.2") == 0 && strcmp(u.port, "80") == 0 && strcmp(u.path, "/") == 0);
    CHECK(!nu_parse_url("https://example.com/", &u));
    CHECK(!nu_parse_url("http://example.com:0/", &u));
    CHECK(!nu_parse_url("http://example.com:70000/", &u));
    CHECK(!nu_parse_url("http://example.com/a\r\nX-Inject: 1", &u));
    CHECK(!nu_parse_url("http:///nohost", &u));

    /* 4. HTTP header parser */
    struct nu_http_resp_meta m;
    const char *h1 = "HTTP/1.1 200 OK\r\nContent-Length: 18\r\nConnection: close";
    CHECK(nu_http_parse_headers(h1, strlen(h1), &m));
    CHECK(m.status_code == 200 && m.has_content_length && m.content_length == 18U && !m.is_chunked);

    const char *h2 = "HTTP/1.1 200 OK\r\ntransfer-encoding: gzip, CHUNKED";
    CHECK(nu_http_parse_headers(h2, strlen(h2), &m));
    CHECK(m.status_code == 200 && m.is_chunked && !m.has_content_length);

    const char *hbad = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6";
    CHECK(!nu_http_parse_headers(hbad, strlen(hbad), &m));
    CHECK(!nu_http_parse_headers("GARBAGE", 7U, &m));

    /* 5. Streaming chunked decoder (1 byte at a time!) */
    const char *chunked = "5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n";
    struct nu_chunk_dec dec;
    nu_chunk_dec_init(&dec);
    uint8_t out[64];
    size_t total_out = 0U;
    for (size_t i = 0U; chunked[i] != '\0'; ++i) {
        uint8_t b = (uint8_t)chunked[i];
        uint8_t step[4];
        size_t got = 0U;
        CHECK(nu_chunk_dec_feed(&dec, &b, 1U, step, &got));
        if (got > 0U) {
            memcpy(out + total_out, step, got);
            total_out += got;
        }
    }
    CHECK(dec.state == NU_CH_DONE && total_out == 11U && memcmp(out, "hello world", 11U) == 0);
    return 0;
}

struct srv_cfg {
    int listen_fd;
    int port;
    int mode; /* 0 = TCP upper echo, 1 = UDP echo, 2 = HTTP/1.1 server (3 reqs) */
};

static void *srv_thread_fn(void *arg)
{
    struct srv_cfg *cfg = (struct srv_cfg *)arg;
    if (cfg->mode == 0) {
        int cfd = accept(cfg->listen_fd, NULL, NULL);
        if (cfd >= 0) {
            char buf[256];
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n > 0) {
                for (ssize_t i = 0; i < n; ++i) {
                    if (buf[i] >= 'a' && buf[i] <= 'z') buf[i] = (char)(buf[i] - 'a' + 'A');
                }
                (void)send(cfd, buf, (size_t)n, 0);
            }
            close(cfd);
        }
    } else if (cfg->mode == 1) {
        char buf[256];
        struct sockaddr_in peer;
        socklen_t plen = (socklen_t)sizeof(peer);
        ssize_t n = recvfrom(cfg->listen_fd, buf, sizeof(buf) - 6U, 0, (struct sockaddr *)&peer, &plen);
        if (n > 0) {
            char rep[264];
            memcpy(rep, "udp:", 4U);
            memcpy(rep + 4U, buf, (size_t)n);
            (void)sendto(cfg->listen_fd, rep, (size_t)n + 4U, 0, (struct sockaddr *)&peer, plen);
        }
    } else if (cfg->mode == 2) {
        for (int req = 0; req < 3; ++req) {
            int cfd = accept(cfg->listen_fd, NULL, NULL);
            if (cfd < 0) break;
            char reqbuf[512];
            ssize_t n = recv(cfd, reqbuf, sizeof(reqbuf) - 1U, 0);
            if (n > 0) {
                reqbuf[n] = '\0';
                const char *resp =
                    "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found";
                if (strncmp(reqbuf, "GET /hello ", 11U) == 0) {
                    resp = "HTTP/1.1 200 OK\r\nContent-Length: 12\r\nConnection: close\r\n\r\nhello-world\n";
                } else if (strncmp(reqbuf, "GET /chunked ", 13U) == 0) {
                    resp = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                           "4\r\npart\r\n2\r\n-2\r\n0\r\n\r\n";
                }
                (void)send(cfd, resp, strlen(resp), 0);
            }
            close(cfd);
        }
    }
    return NULL;
}

static int bind_ephemeral_loopback(int socktype, int *port_out)
{
    int fd = socket(AF_INET, socktype, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    if (bind(fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    if (socktype == SOCK_STREAM && listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t alen = (socklen_t)sizeof(sa);
    if (getsockname(fd, (struct sockaddr *)&sa, &alen) != 0) {
        close(fd);
        return -1;
    }
    *port_out = (int)ntohs(sa.sin_port);
    return fd;
}

static int test_live_loopback_applets(const char *dir)
{
    char out[1024] = {0};

    /* 1. host 127.0.0.1 + negative option check */
    char *hargs[] = {"host", "-4", "127.0.0.1", NULL};
    CHECK(run_applet_io(nu_cmd_host, 3, hargs, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "127.0.0.1 has address 127.0.0.1") != NULL);
    char *hbad[] = {"host", "-Z", "127.0.0.1", NULL};
    CHECK(run_applet_io(nu_cmd_host, 3, hbad, NULL, out, sizeof(out)) != 0);

    /* 2. nc TCP client against loopback echo server */
    int tcp_port = 0;
    int tfd = bind_ephemeral_loopback(SOCK_STREAM, &tcp_port);
    CHECK(tfd >= 0);
    struct srv_cfg tcfg = {.listen_fd = tfd, .port = tcp_port, .mode = 0};
    pthread_t th;
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &tcfg) == 0);
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%d", tcp_port);
    char *nc_tcp[] = {"nc", "-4", "-w", "2", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 6, nc_tcp, "ping-tcp\n", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "PING-TCP\n") == 0);
    CHECK(pthread_join(th, NULL) == 0);
    close(tfd);

    /* 3. nc -u UDP client against loopback UDP echo server */
    int udp_port = 0;
    int ufd = bind_ephemeral_loopback(SOCK_DGRAM, &udp_port);
    CHECK(ufd >= 0);
    struct srv_cfg ucfg = {.listen_fd = ufd, .port = udp_port, .mode = 1};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &ucfg) == 0);
    snprintf(pstr, sizeof(pstr), "%d", udp_port);
    char *nc_udp[] = {"nc", "-4", "-u", "-w", "2", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 7, nc_udp, "dgram", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "udp:dgram") == 0);
    CHECK(pthread_join(th, NULL) == 0);
    close(ufd);

    /* 4. httpget against loopback HTTP/1.1 server (/hello -o, /chunked -i, /404) */
    int http_port = 0;
    int hfd = bind_ephemeral_loopback(SOCK_STREAM, &http_port);
    CHECK(hfd >= 0);
    struct srv_cfg hcfg = {.listen_fd = hfd, .port = http_port, .mode = 2};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &hcfg) == 0);

    char url1[128], url2[128], url3[128], out_file[256];
    snprintf(url1, sizeof(url1), "http://127.0.0.1:%d/hello", http_port);
    snprintf(url2, sizeof(url2), "http://127.0.0.1:%d/chunked", http_port);
    snprintf(url3, sizeof(url3), "http://127.0.0.1:%d/missing", http_port);
    snprintf(out_file, sizeof(out_file), "%s/http_out.txt", dir);

    char *hg1[] = {"httpget", "-o", out_file, url1, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 4, hg1, NULL, out, sizeof(out)) == 0);
    FILE *fp = fopen(out_file, "rb");
    CHECK(fp != NULL);
    char fbuf[64] = {0};
    size_t fn = fread(fbuf, 1U, sizeof(fbuf) - 1U, fp);
    fclose(fp);
    (void)unlink(out_file);
    CHECK(fn == 12U && strcmp(fbuf, "hello-world\n") == 0);

    char *hg2[] = {"httpget", "-i", url2, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 3, hg2, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "HTTP/1.1 200 OK") != NULL && strstr(out, "part-2") != NULL);

    char *hg3[] = {"httpget", url3, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 2, hg3, NULL, out, sizeof(out)) != 0);
    CHECK(strcmp(out, "not found") == 0);

    CHECK(pthread_join(th, NULL) == 0);
    close(hfd);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_nu_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_protocol_cores() != 0) rc = 1;
    else if (test_live_loopback_applets(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_net_utils_test: PASS\n");
    return 0;
}
