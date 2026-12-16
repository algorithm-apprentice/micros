#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_core.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<crypt.h>)
#include <crypt.h>
#endif
#endif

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

static int run_applet_closed_stdin(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    char *stdout_buf,
    size_t stdout_cap
)
{
    int out_p[2] = {-1, -1};
    int saved_in = dup(STDIN_FILENO);
    int saved_out = dup(STDOUT_FILENO);
    if (saved_in < 0 || saved_out < 0 || pipe(out_p) != 0) {
        if (saved_in >= 0) close(saved_in);
        if (saved_out >= 0) close(saved_out);
        if (out_p[0] >= 0) { close(out_p[0]); close(out_p[1]); }
        return -1;
    }
    (void)fflush(stdout);
    (void)dup2(out_p[1], STDOUT_FILENO);
    close(out_p[1]);
    close(STDIN_FILENO);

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
    CHECK(nu_icmp4_build_echo(tx, sizeof(tx), 1U, 1U, NULL, 4U) == 0U);
    CHECK(nu_icmp6_build_echo(tx, sizeof(tx), 1U, 1U, NULL, 4U) == 0U);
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
    /* Reject non-ICMP protocol and malformed/truncated ip_tot */
    ip4_pkt[9] = 17U;
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 7U, &ttl, &ilen));
    ip4_pkt[9] = 1U;
    ip4_pkt[3] = 0U; /* ip_tot < ihl */
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 7U, &ttl, &ilen));
    ip4_pkt[3] = (uint8_t)(20U + elen + 4U); /* ip_tot > len */
    CHECK(!nu_icmp4_parse_reply(ip4_pkt, 20U + elen, 0x1234U, 7U, &ttl, &ilen));
    ip4_pkt[3] = (uint8_t)(20U + elen);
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
    CHECK(nu_parse_url("http://10.0.2.2:0080/canon", &u));
    CHECK(strcmp(u.host, "10.0.2.2") == 0 && strcmp(u.port, "80") == 0 && strcmp(u.path, "/canon") == 0);
    CHECK(nu_parse_url("http://10.0.2.2", &u));
    CHECK(strcmp(u.host, "10.0.2.2") == 0 && strcmp(u.port, "80") == 0 && strcmp(u.path, "/") == 0);
    CHECK(nu_parse_url("https://example.com/", &u));
    CHECK(u.is_https && strcmp(u.host, "example.com") == 0 && strcmp(u.port, "443") == 0 && strcmp(u.path, "/") == 0);
    CHECK(!nu_parse_url("ftp://example.com/", &u));
    CHECK(!nu_parse_url("http://[peer.micros.test]/hello", &u));
    CHECK(!nu_parse_url("http://example.com:0/", &u));
    CHECK(!nu_parse_url("http://example.com:70000/", &u));
    CHECK(!nu_parse_url("http://example.com/a\r\nX-Inject: 1", &u));
    CHECK(!nu_parse_url("http:///nohost", &u));

    /* 4. HTTP header parser (RFC 9112 §6.3 framing rules) */
    struct nu_http_resp_meta m;
    const char *h1 = "HTTP/1.1 200 OK\r\nContent-Length: 18\r\nConnection: close";
    CHECK(nu_http_parse_headers(h1, strlen(h1), &m));
    CHECK(m.status_code == 200 && m.has_content_length && m.content_length == 18U && !m.is_chunked);

    const char *h2 = "HTTP/1.1 200 OK\r\ntransfer-encoding: gzip, CHUNKED";
    CHECK(nu_http_parse_headers(h2, strlen(h2), &m));
    CHECK(m.status_code == 200 && m.is_chunked && !m.has_content_length);

    const char *hbad1 = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6";
    const char *hbad2 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 5";
    const char *hbad3 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\nContent-Length: 5";
    const char *hbad4 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked, gzip";
    const char *hbad5 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked foo";
    const char *hbad6 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: identity";
    CHECK(!nu_http_parse_headers(hbad1, strlen(hbad1), &m));
    CHECK(!nu_http_parse_headers(hbad2, strlen(hbad2), &m));
    CHECK(!nu_http_parse_headers(hbad3, strlen(hbad3), &m));
    CHECK(!nu_http_parse_headers(hbad4, strlen(hbad4), &m));
    CHECK(!nu_http_parse_headers(hbad5, strlen(hbad5), &m));
    CHECK(!nu_http_parse_headers(hbad6, strlen(hbad6), &m));
    CHECK(!nu_http_parse_headers("GARBAGE", 7U, &m));

    /* 5. Streaming chunked decoder (1 byte at a time + OWS/invalid rejection) */
    const char *chunked = "5 \t;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n";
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

    const char *bad_chunk = "5 junk\r\nhello\r\n0\r\n\r\n";
    nu_chunk_dec_init(&dec);
    size_t bad_got = 0U;
    CHECK(!nu_chunk_dec_feed(&dec, (const uint8_t *)bad_chunk, strlen(bad_chunk), out, &bad_got));
    return 0;
}

struct srv_cfg {
    int listen_fd;
    int port;
    int stop_fd;
    int mode; /* 0 = TCP upper echo, 1 = UDP echo, 2 = HTTP/1.1 server (4 reqs), 3 = HTTP stall, 4 = TCP push-and-close */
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
        for (int req = 0; req < 4; ++req) {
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
                } else if (strncmp(reqbuf, "GET /nocontent ", 15U) == 0) {
                    resp = "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
                }
                (void)send(cfd, resp, strlen(resp), 0);
            }
            close(cfd);
        }
    } else if (cfg->mode == 3) {
        int cfd = accept(cfg->listen_fd, NULL, NULL);
        if (cfd >= 0) {
            char reqbuf[512];
            (void)recv(cfd, reqbuf, sizeof(reqbuf), 0);
            const char *partial = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\npartial";
            (void)send(cfd, partial, strlen(partial), 0);
            /* Hold open until main thread signals via stop_fd after httpget times out. */
            struct pollfd sp = {.fd = cfg->stop_fd, .events = POLLIN, .revents = 0};
            (void)poll(&sp, 1U, 5000);
            close(cfd);
        }
    } else if (cfg->mode == 4) {
        int cfd = accept(cfg->listen_fd, NULL, NULL);
        if (cfd >= 0) {
            const char *msg = "closed-in-ok\n";
            (void)send(cfd, msg, strlen(msg), 0);
            close(cfd);
        }
    }
    return NULL;
}

struct nc_client_cfg {
    int port;
    int stop_fd;
    bool udp;
    char reply[128];
    bool ok;
};

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0U;
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void *nc_client_thread_fn(void *arg)
{
    struct nc_client_cfg *cfg = (struct nc_client_cfg *)arg;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons((uint16_t)cfg->port);

    uint64_t deadline = monotonic_ms() + 3000U;
    if (!cfg->udp) {
        int fd = -1;
        while (monotonic_ms() < deadline) {
            fd = socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) break;
            if (connect(fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) == 0) {
                break;
            }
            close(fd);
            fd = -1;
            sched_yield();
        }
        if (fd < 0) {
            return NULL;
        }
        const char *msg = "from-client\n";
        if (send(fd, msg, strlen(msg), 0) == (ssize_t)strlen(msg)) {
            (void)shutdown(fd, SHUT_WR);
            size_t pos = 0U;
            for (;;) {
                ssize_t n = recv(fd, cfg->reply + pos, sizeof(cfg->reply) - 1U - pos, 0);
                if (n <= 0) break;
                pos += (size_t)n;
                if (pos + 1U >= sizeof(cfg->reply)) break;
            }
            cfg->reply[pos] = '\0';
            cfg->ok = true;
        }
        close(fd);
    } else {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return NULL;
        if (connect(fd, (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)) != 0) {
            close(fd);
            return NULL;
        }
        const char *msg = "udp-listen-msg";
        while (monotonic_ms() < deadline) {
            (void)send(fd, msg, strlen(msg), 0);
            struct pollfd sp = {.fd = cfg->stop_fd, .events = POLLIN, .revents = 0};
            if (poll(&sp, 1U, 5) > 0) {
                cfg->ok = true;
                break;
            }
        }
        close(fd);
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

static int reserve_free_port(int socktype)
{
    int port = 0;
    int fd = bind_ephemeral_loopback(socktype, &port);
    if (fd < 0) return -1;
    close(fd);
    return port;
}

static int test_live_loopback_applets(const char *dir)
{
    char out[1024] = {0};

    /* 1. host 127.0.0.1 + CLI -- / negative option checks across all 4 applets */
    char *hargs[] = {"host", "-4", "127.0.0.1", NULL};
    CHECK(run_applet_io(nu_cmd_host, 3, hargs, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "127.0.0.1 has address 127.0.0.1") != NULL);
    char *hbad[] = {"host", "-Z", "127.0.0.1", NULL};
    CHECK(run_applet_io(nu_cmd_host, 3, hbad, NULL, out, sizeof(out)) != 0);
    char *hdd[] = {"host", "127.0.0.1", "--", "extra", NULL};
    CHECK(run_applet_io(nu_cmd_host, 4, hdd, NULL, out, sizeof(out)) != 0);
    char *pdd[] = {"ping", "--", "127.0.0.1", "extra", NULL};
    CHECK(run_applet_io(nu_cmd_ping, 4, pdd, NULL, out, sizeof(out)) != 0);
    char *ndd[] = {"nc", "--", "127.0.0.1", "80", "extra", NULL};
    CHECK(run_applet_io(nu_cmd_nc, 5, ndd, NULL, out, sizeof(out)) != 0);
    char *gdd[] = {"httpget", "--", "http://127.0.0.1/a", "http://127.0.0.1/b", NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 4, gdd, NULL, out, sizeof(out)) != 0);

    /* 2. nc TCP client against loopback echo server */
    int tcp_port = 0;
    int tfd = bind_ephemeral_loopback(SOCK_STREAM, &tcp_port);
    CHECK(tfd >= 0);
    struct srv_cfg tcfg = {.listen_fd = tfd, .port = tcp_port, .stop_fd = -1, .mode = 0};
    pthread_t th;
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &tcfg) == 0);
    char pstr[16];
    snprintf(pstr, sizeof(pstr), "%d", tcp_port);
    char *nc_tcp[] = {"nc", "-4", "-w", "2", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 6, nc_tcp, "ping-tcp\n", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "PING-TCP\n") == 0);
    CHECK(pthread_join(th, NULL) == 0);
    close(tfd);

    /* 2b. nc TCP client with closed stdin (POLLNVAL must not spin) */
    int cport = 0;
    int cfd = bind_ephemeral_loopback(SOCK_STREAM, &cport);
    CHECK(cfd >= 0);
    struct srv_cfg ccfg = {.listen_fd = cfd, .port = cport, .stop_fd = -1, .mode = 4};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &ccfg) == 0);
    snprintf(pstr, sizeof(pstr), "%d", cport);
    char *nc_closed[] = {"nc", "-4", "-w", "2", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_closed_stdin(nu_cmd_nc, 6, nc_closed, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "closed-in-ok\n") == 0);
    CHECK(pthread_join(th, NULL) == 0);
    close(cfd);

    /* 2c. nc -l TCP listen mode */
    int lport = reserve_free_port(SOCK_STREAM);
    CHECK(lport > 0);
    struct nc_client_cfg lcli = {.port = lport, .stop_fd = -1, .udp = false, .reply = {0}, .ok = false};
    CHECK(pthread_create(&th, NULL, nc_client_thread_fn, &lcli) == 0);
    snprintf(pstr, sizeof(pstr), "%d", lport);
    char *nc_listen[] = {"nc", "-l", "-w", "3", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 6, nc_listen, "from-nc-listen\n", out, sizeof(out)) == 0);
    CHECK(pthread_join(th, NULL) == 0);
    CHECK(lcli.ok && strcmp(out, "from-client\n") == 0 && strcmp(lcli.reply, "from-nc-listen\n") == 0);

    /* 2d. nc -u -l UDP listen mode */
    int ulport = reserve_free_port(SOCK_DGRAM);
    CHECK(ulport > 0);
    int stop_p[2] = {-1, -1};
    CHECK(pipe(stop_p) == 0);
    struct nc_client_cfg ucli = {.port = ulport, .stop_fd = stop_p[0], .udp = true, .reply = {0}, .ok = false};
    CHECK(pthread_create(&th, NULL, nc_client_thread_fn, &ucli) == 0);
    snprintf(pstr, sizeof(pstr), "%d", ulport);
    char *nc_ulisten[] = {"nc", "-u", "-l", "-w", "3", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 7, nc_ulisten, NULL, out, sizeof(out)) == 0);
    close(stop_p[1]);
    CHECK(pthread_join(th, NULL) == 0);
    close(stop_p[0]);
    CHECK(ucli.ok && strcmp(out, "udp-listen-msg") == 0);

    /* 3. nc -u UDP client against loopback UDP echo server */
    int udp_port = 0;
    int ufd = bind_ephemeral_loopback(SOCK_DGRAM, &udp_port);
    CHECK(ufd >= 0);
    struct srv_cfg ucfg = {.listen_fd = ufd, .port = udp_port, .stop_fd = -1, .mode = 1};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &ucfg) == 0);
    snprintf(pstr, sizeof(pstr), "%d", udp_port);
    char *nc_udp[] = {"nc", "-4", "-u", "-w", "2", "127.0.0.1", pstr, NULL};
    CHECK(run_applet_io(nu_cmd_nc, 7, nc_udp, "dgram", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "udp:dgram") == 0);
    CHECK(pthread_join(th, NULL) == 0);
    close(ufd);

    /* 4. httpget against loopback HTTP/1.1 server (/hello -o, /chunked -i, /nocontent 204, /404) */
    int http_port = 0;
    int hfd = bind_ephemeral_loopback(SOCK_STREAM, &http_port);
    CHECK(hfd >= 0);
    struct srv_cfg hcfg = {.listen_fd = hfd, .port = http_port, .stop_fd = -1, .mode = 2};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &hcfg) == 0);

    char url1[128], url2[128], url3[128], url4[128], out_file[256];
    snprintf(url1, sizeof(url1), "http://127.0.0.1:%d/hello", http_port);
    snprintf(url2, sizeof(url2), "http://127.0.0.1:%d/chunked", http_port);
    snprintf(url3, sizeof(url3), "http://127.0.0.1:%d/nocontent", http_port);
    snprintf(url4, sizeof(url4), "http://127.0.0.1:%d/missing", http_port);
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
    CHECK(run_applet_io(nu_cmd_httpget, 2, hg3, NULL, out, sizeof(out)) == 0);
    CHECK(out[0] == '\0');

    char *hg4[] = {"httpget", url4, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 2, hg4, NULL, out, sizeof(out)) != 0);
    CHECK(strcmp(out, "not found") == 0);

    CHECK(pthread_join(th, NULL) == 0);
    close(hfd);

    /* 4b. httpget must fail (not silently truncate!) on stalled close-delimited response */
    int stall_port = 0;
    int sfd = bind_ephemeral_loopback(SOCK_STREAM, &stall_port);
    CHECK(sfd >= 0);
    CHECK(pipe(stop_p) == 0);
    struct srv_cfg scfg = {.listen_fd = sfd, .port = stall_port, .stop_fd = stop_p[0], .mode = 3};
    CHECK(pthread_create(&th, NULL, srv_thread_fn, &scfg) == 0);
    snprintf(url1, sizeof(url1), "http://127.0.0.1:%d/stall", stall_port);
    char *hg_stall[] = {"httpget", "-w", "1", url1, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 4, hg_stall, NULL, out, sizeof(out)) != 0);
    close(stop_p[1]);
    CHECK(pthread_join(th, NULL) == 0);
    close(stop_p[0]);
    close(sfd);
    return 0;
}

static int test_daemon_cores(void)
{
    char clean[512];
    CHECK(nu_httpd_decode_clean_path("/a/b/c.txt?x=1#top", clean, sizeof(clean)) == 0
          && strcmp(clean, "/a/b/c.txt") == 0);
    CHECK(nu_httpd_decode_clean_path("/hello%20world//./sub/", clean, sizeof(clean)) == 0
          && strcmp(clean, "/hello world/sub") == 0);
    CHECK(nu_httpd_decode_clean_path("/", clean, sizeof(clean)) == 0 && strcmp(clean, "/") == 0);
    CHECK(nu_httpd_decode_clean_path("/../etc/shadow", clean, sizeof(clean)) == 403);
    CHECK(nu_httpd_decode_clean_path("/a/%2e%2e/b", clean, sizeof(clean)) == 403);
    CHECK(nu_httpd_decode_clean_path("/a\\b", clean, sizeof(clean)) == 403);
    CHECK(nu_httpd_decode_clean_path("/a%00b", clean, sizeof(clean)) == 400);
    CHECK(nu_httpd_decode_clean_path("/a%ZZ", clean, sizeof(clean)) == 400);
    CHECK(nu_httpd_decode_clean_path("relative", clean, sizeof(clean)) == 400);

    struct nu_httpd_req req;
    const char *r1 = "GET /index.html HTTP/1.1\r\nHost: example\r\n\r\n";
    CHECK(nu_httpd_parse_request(r1, strlen(r1), &req) == 0
          && strcmp(req.method, "GET") == 0 && strcmp(req.path, "/index.html") == 0
          && req.keep_alive && req.has_host && !req.has_range);

    const char *r_nohost = "GET / HTTP/1.1\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_nohost, strlen(r_nohost), &req) == 400);

    const char *r_10 = "HEAD /f.txt HTTP/1.0\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_10, strlen(r_10), &req) == 0
          && strcmp(req.method, "HEAD") == 0 && !req.keep_alive);

    const char *r_post = "POST /f.txt HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_post, strlen(r_post), &req) == 405);

    const char *r_unk = "FOOBAR / HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_unk, strlen(r_unk), &req) == 501);

    const char *r_rng = "GET /f.txt HTTP/1.1\r\nHost: x\r\nRange: bytes=2-5\r\nIf-None-Match: \"abc\"\r\nConnection: close\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_rng, strlen(r_rng), &req) == 0
          && !req.keep_alive && req.has_range && req.range_start == 2U && req.range_end == 5U
          && strcmp(req.if_none_match, "\"abc\"") == 0);
    uint64_t roff = 0U, rlen = 0U;
    CHECK(nu_httpd_resolve_range(&req, 10U, &roff, &rlen) == 206 && roff == 2U && rlen == 4U);
    CHECK(nu_httpd_resolve_range(&req, 2U, &roff, &rlen) == 416);

    const char *r_suf = "GET /f.txt HTTP/1.1\r\nHost: x\r\nRange: bytes=-4\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_suf, strlen(r_suf), &req) == 0 && req.range_suffix);
    CHECK(nu_httpd_resolve_range(&req, 10U, &roff, &rlen) == 206 && roff == 6U && rlen == 4U);

    /* UINT64_MAX explicit start must NOT collide with suffix range sentinel */
    const char *r_u64max = "GET /f.txt HTTP/1.1\r\nHost: x\r\nRange: bytes=18446744073709551615-\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_u64max, strlen(r_u64max), &req) == 0 && !req.range_suffix);
    CHECK(nu_httpd_resolve_range(&req, 16U, &roff, &rlen) == 416);
    const char *r_u64eq = "GET /f.txt HTTP/1.1\r\nHost: x\r\nRange: bytes=18446744073709551615-18446744073709551615\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_u64eq, strlen(r_u64eq), &req) == 0 && !req.range_suffix);
    CHECK(nu_httpd_resolve_range(&req, 16U, &roff, &rlen) == 416);

    /* Request smuggling / framing hardening on GET/HEAD */
    const char *r_cl = "GET /f.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_cl, strlen(r_cl), &req) == 400);
    const char *r_cl0 = "GET /f.txt HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_cl0, strlen(r_cl0), &req) == 0);
    const char *r_te = "GET /f.txt HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_te, strlen(r_te), &req) == 400);
    const char *r_badhdr = "GET /f.txt HTTP/1.1\r\nBad Name: x\r\nHost: x\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_badhdr, strlen(r_badhdr), &req) == 400);
    const char r_nul[] = "GET /f.txt\0/bad HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(nu_httpd_parse_request(r_nul, sizeof(r_nul) - 1U, &req) == 400);

    CHECK(strstr(nu_httpd_mime_type("/a/b.html"), "text/html") != NULL);
    CHECK(strstr(nu_httpd_mime_type("/a/b.json"), "application/json") != NULL);
    CHECK(strstr(nu_httpd_mime_type("/a/b.c"), "text/plain") != NULL);
    CHECK(strstr(nu_httpd_mime_type("/a/bin"), "application/octet-stream") != NULL);

    /* Telnet RFC 854 IAC + CRLF / CR-NUL / split-packet / escaped IAC-IAC inside SB filtering */
    struct nu_telnet_filter tf;
    nu_telnet_filter_init(&tf);
    uint8_t raw1[] = {0xff, 0xfb, 0x01, 'a', 'l', 'i', 'c', 'e', '\r'};
    uint8_t raw2[] = {'\n', 0xff, 0xfa, 0x18, 0xff, 0xff, 0xf0, 'X', 0xff, 0xf0, 'p', 'w', '\r', 0x00, 0xff, 0xff, 'Z'};
    uint8_t out[64];
    size_t n1 = nu_telnet_filter_feed(&tf, raw1, sizeof(raw1), out, sizeof(out));
    size_t n2 = nu_telnet_filter_feed(&tf, raw2, sizeof(raw2), out + n1, sizeof(out) - n1);
    CHECK(tf.saw_iac && n1 == 6U && memcmp(out, "alice\n", 6U) == 0);
    CHECK(n2 == 5U && out[6] == 'p' && out[7] == 'w' && out[8] == '\n'
          && out[9] == 0xffU && out[10] == 'Z');

    CHECK(nu_ct_eq("abc", "abc") && !nu_ct_eq("abc", "abd") && !nu_ct_eq("abc", "ab"));
    char sec[16] = "secret";
    nu_zero_mem(sec, sizeof(sec));
    CHECK(sec[0] == 0 && sec[5] == 0);
    return 0;
}

static int tcp_connect_loopback(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = htons((uint16_t)port);
    if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool tcp_send_all(int fd, const void *buf, size_t len)
{
    size_t sent = 0U;
    while (sent < len) {
        ssize_t w = send(fd, (const uint8_t *)buf + sent, len - sent, 0);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return false;
        }
        sent += (size_t)w;
    }
    return true;
}

static ssize_t tcp_recv_until(int fd, char *buf, size_t cap, const char *needle, int timeout_ms)
{
    size_t pos = 0U;
    uint64_t deadline = monotonic_ms() + (uint64_t)timeout_ms;

    buf[0] = '\0';
    while (pos + 1U < cap) {
        if (needle != NULL && strstr(buf, needle) != NULL) {
            return (ssize_t)pos;
        }
        uint64_t now = monotonic_ms();
        if (now >= deadline) break;
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1U, (int)(deadline - now));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pr == 0) break;
        ssize_t n = recv(fd, buf + pos, cap - 1U - pos, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        pos += (size_t)n;
        buf[pos] = '\0';
    }
    return (ssize_t)pos;
}

static pid_t spawn_daemon_and_get_port(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    int *port_out
)
{
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        _exit(fn(argc, argv));
    }
    close(pfd[1]);
    char line[256];
    size_t pos = 0U;
    while (pos + 1U < sizeof(line)) {
        ssize_t r = read(pfd[0], line + pos, 1U);
        if (r <= 0) break;
        if (line[pos] == '\n') {
            line[pos] = '\0';
            break;
        }
        ++pos;
    }
    line[pos] = '\0';
    close(pfd[0]);
    const char *lp = strstr(line, "listening ");
    if (lp == NULL) return -1;
    const char *col = strrchr(lp, ':');
    if (col == NULL) return -1;
    *port_out = atoi(col + 1);
    return *port_out > 0 ? pid : -1;
}

static bool write_text_file(const char *path, const char *text)
{
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) return false;
    bool ok = fwrite(text, 1U, strlen(text), fp) == strlen(text);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static int test_live_httpd(const char *dir)
{
    char docroot[256], sub[300], listdir[300], f1[300], f2[300], f3[300], f4[300], sym[300], pidf[300];
    snprintf(docroot, sizeof(docroot), "%s/www", dir);
    snprintf(sub, sizeof(sub), "%s/sub", docroot);
    snprintf(listdir, sizeof(listdir), "%s/list", docroot);
    snprintf(f1, sizeof(f1), "%s/hello.txt", docroot);
    snprintf(f2, sizeof(f2), "%s/index.html", sub);
    snprintf(f3, sizeof(f3), "%s/a.txt", listdir);
    snprintf(f4, sizeof(f4), "%s/b<1>.txt", listdir);
    snprintf(sym, sizeof(sym), "%s/escape", docroot);
    snprintf(pidf, sizeof(pidf), "%s/httpd.pid", dir);

    CHECK(mkdir(docroot, 0755) == 0 && mkdir(sub, 0755) == 0 && mkdir(listdir, 0755) == 0);
    CHECK(write_text_file(f1, "0123456789ABCDEF"));
    CHECK(write_text_file(f2, "<h1>sub-index</h1>"));
    CHECK(write_text_file(f3, "a"));
    CHECK(write_text_file(f4, "b"));
    CHECK(symlink("/etc/passwd", sym) == 0);

    char *hargs[] = {"httpd", "-b", "127.0.0.1", "-p", "0", "-d", docroot, "-P", pidf, NULL};
    int port = 0;
    pid_t pid = spawn_daemon_and_get_port(nu_cmd_httpd, 9, hargs, &port);
    CHECK(pid > 0 && port > 0);
    struct stat pst;
    CHECK(stat(pidf, &pst) == 0);

    /* Open two concurrent clients to prove non-blocking multiplexing */
    int c1 = tcp_connect_loopback(port);
    int c2 = tcp_connect_loopback(port);
    CHECK(c1 >= 0 && c2 >= 0);

    /* Conn 1: keep-alive GET /hello.txt */
    const char *req1 = "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\n\r\n";
    CHECK(tcp_send_all(c1, req1, strlen(req1)));
    char buf[2048];
    CHECK(tcp_recv_until(c1, buf, sizeof(buf), "0123456789ABCDEF", 3000) > 0);
    CHECK(strstr(buf, "HTTP/1.1 200 OK") != NULL && strstr(buf, "ETag: \"") != NULL);
    const char *etp = strstr(buf, "ETag: ");
    const char *ete = etp != NULL ? strstr(etp, "\r\n") : NULL;
    CHECK(etp != NULL && ete != NULL);
    char etag[64];
    size_t elen = (size_t)(ete - (etp + 6));
    CHECK(elen < sizeof(etag));
    memcpy(etag, etp + 6, elen);
    etag[elen] = '\0';

    /* Conn 2 interleaved while Conn 1 stays open: HEAD /hello.txt + Connection: close */
    const char *req2 = "HEAD /hello.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    CHECK(tcp_send_all(c2, req2, strlen(req2)));
    CHECK(tcp_recv_until(c2, buf, sizeof(buf), NULL, 3000) > 0);
    CHECK(strstr(buf, "HTTP/1.1 200 OK") != NULL
          && strstr(buf, "Content-Length: 16\r\n") != NULL
          && strstr(buf, "0123456789ABCDEF") == NULL);
    close(c2);

    /* Conn 1 reused: If-None-Match -> 304, Range -> 206, bad Range -> 416 */
    char req_inm[256];
    snprintf(req_inm, sizeof(req_inm),
             "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nIf-None-Match: %s\r\n\r\n", etag);
    CHECK(tcp_send_all(c1, req_inm, strlen(req_inm)));
    CHECK(tcp_recv_until(c1, buf, sizeof(buf), "\r\n\r\n", 3000) > 0);
    CHECK(strstr(buf, "HTTP/1.1 304 Not Modified") != NULL);

    const char *req_rng = "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nRange: bytes=4-9\r\n\r\n";
    CHECK(tcp_send_all(c1, req_rng, strlen(req_rng)));
    CHECK(tcp_recv_until(c1, buf, sizeof(buf), "456789", 3000) > 0);
    CHECK(strstr(buf, "HTTP/1.1 206 Partial Content") != NULL
          && strstr(buf, "Content-Range: bytes 4-9/16") != NULL);

    const char *req_416 = "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nRange: bytes=99-\r\nConnection: close\r\n\r\n";
    CHECK(tcp_send_all(c1, req_416, strlen(req_416)));
    CHECK(tcp_recv_until(c1, buf, sizeof(buf), NULL, 3000) > 0);
    CHECK(strstr(buf, "HTTP/1.1 416 Range Not Satisfiable") != NULL);
    close(c1);

    /* Subdirectory index, HTML-escaped listing, traversal 403, symlink escape 403, 404, 405 */
    const struct {
        const char *req;
        const char *expect1;
        const char *expect2;
    } cases[] = {
        {"GET /sub HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "200 OK", "<h1>sub-index</h1>"},
        {"GET /list HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "200 OK", "b&lt;1&gt;.txt"},
        {"GET /../etc/passwd HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "403 Forbidden", NULL},
        {"GET /escape HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "403 Forbidden", NULL},
        {"GET /missing HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "404 Not Found", NULL},
        {"POST /hello.txt HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", "405 Method Not Allowed", "Allow: GET, HEAD"},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int fd = tcp_connect_loopback(port);
        CHECK(fd >= 0);
        CHECK(tcp_send_all(fd, cases[i].req, strlen(cases[i].req)));
        CHECK(tcp_recv_until(fd, buf, sizeof(buf), NULL, 3000) > 0);
        CHECK(strstr(buf, cases[i].expect1) != NULL);
        if (cases[i].expect2 != NULL) {
            CHECK(strstr(buf, cases[i].expect2) != NULL);
        }
        close(fd);
    }

    /* HEAD error response on keep-alive MUST transmit zero body, preserving framing for next request */
    {
        int hka = tcp_connect_loopback(port);
        CHECK(hka >= 0);
        const char *pipe_req =
            "HEAD /missing HTTP/1.1\r\nHost: localhost\r\n\r\n"
            "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        CHECK(tcp_send_all(hka, pipe_req, strlen(pipe_req)));
        CHECK(tcp_recv_until(hka, buf, sizeof(buf), NULL, 3000) > 0);
        const char *p404 = strstr(buf, "HTTP/1.1 404 Not Found");
        const char *p200 = strstr(buf, "HTTP/1.1 200 OK");
        CHECK(p404 != NULL && p200 != NULL && p200 > p404
              && strstr(buf, "\r\n\r\nHTTP/1.1 200 OK") != NULL
              && strstr(p200, "0123456789ABCDEF") != NULL);
        close(hka);
    }

    /* Mixed \n\n followed by \r\n\r\n pipelined requests must both be served */
    {
        int pmix = tcp_connect_loopback(port);
        CHECK(pmix >= 0);
        const char *mix_req =
            "GET /sub HTTP/1.1\nHost: localhost\n\n"
            "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        CHECK(tcp_send_all(pmix, mix_req, strlen(mix_req)));
        CHECK(tcp_recv_until(pmix, buf, sizeof(buf), NULL, 3000) > 0);
        CHECK(strstr(buf, "<h1>sub-index</h1>") != NULL
              && strstr(buf, "0123456789ABCDEF") != NULL);
        close(pmix);
    }

    /* End-to-end httpget client -> our httpd */
    char url[128], out[256];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/hello.txt", port);
    char *hg[] = {"httpget", url, NULL};
    CHECK(run_applet_io(nu_cmd_httpget, 2, hg, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "0123456789ABCDEF") == 0);

    CHECK(kill(pid, SIGTERM) == 0);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(stat(pidf, &pst) != 0);

    (void)unlink(sym);
    (void)unlink(f4);
    (void)unlink(f3);
    (void)unlink(f2);
    (void)unlink(f1);
    (void)rmdir(listdir);
    (void)rmdir(sub);
    (void)rmdir(docroot);
    return 0;
}

static int test_live_rlogind(const char *dir)
{
    char adir[256], pwf[300], spf[300], grf[300], pidf[300];
    snprintf(adir, sizeof(adir), "%s/etc", dir);
    snprintf(pwf, sizeof(pwf), "%s/passwd", adir);
    snprintf(spf, sizeof(spf), "%s/shadow", adir);
    snprintf(grf, sizeof(grf), "%s/group", adir);
    snprintf(pidf, sizeof(pidf), "%s/rlogind.pid", dir);
    CHECK(mkdir(adir, 0755) == 0);

    char *h = crypt("s3cr3t!", "$5$testsalt$");
    CHECK(h != NULL && h[0] == '$');
    char hash_copy[128];
    snprintf(hash_copy, sizeof(hash_copy), "%s", h);

    char content[512];
    snprintf(
        content, sizeof(content),
        "tester:x:%u:%u:Test:%s:/bin/sh\n"
        "locked:x:%u:%u:Locked:%s:/bin/sh\n",
        (unsigned)geteuid(), (unsigned)getegid(), dir,
        (unsigned)geteuid(), (unsigned)getegid(), dir
    );
    CHECK(write_text_file(pwf, content));
    snprintf(content, sizeof(content), "tester:%s:::::::\nlocked:!%s:::::::\n", hash_copy, hash_copy);
    CHECK(write_text_file(spf, content));
    snprintf(content, sizeof(content), "grp:x:%u:tester\n", (unsigned)getegid());
    CHECK(write_text_file(grf, content));

    char *rargs[] = {"rlogind", "-b", "127.0.0.1", "-p", "0", "-A", adir, "-P", pidf, NULL};
    int port = 0;
    pid_t pid = spawn_daemon_and_get_port(nu_cmd_rlogind, 9, rargs, &port);
    CHECK(pid > 0 && port > 0);
    struct stat pst;
    CHECK(stat(pidf, &pst) == 0);

    /* A. Interactive: locked user rejected, Telnet IAC + bad pw rejected, valid login -> real PTY shell */
    int fd = tcp_connect_loopback(port);
    CHECK(fd >= 0);
    char buf[2048];
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "login: ", 3000) > 0);

    CHECK(tcp_send_all(fd, "locked\r\n", 8U));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "Password: ", 3000) > 0);
    CHECK(tcp_send_all(fd, "s3cr3t!\r\n", 9U));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "login: ", 3000) > 0);
    CHECK(strstr(buf, "Login incorrect") != NULL);

    uint8_t iac_user[] = {0xff, 0xfb, 0x01, 't', 'e', 's', 't', 'e', 'r', '\r', '\n'};
    CHECK(tcp_send_all(fd, iac_user, sizeof(iac_user)));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "Password: ", 3000) > 0);
    CHECK(tcp_send_all(fd, "wrongpw\r\n", 9U));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "login: ", 3000) > 0);
    CHECK(strstr(buf, "Login incorrect") != NULL);

    CHECK(tcp_send_all(fd, "tester\r\n", 8U));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), "Password: ", 3000) > 0);
    CHECK(tcp_send_all(fd, "s3cr3t!\r\n", 9U));
    const char *cmds = "echo RLOG_PTY_OK; tty; pwd; exit\n";
    CHECK(tcp_send_all(fd, cmds, strlen(cmds)));
    CHECK(tcp_recv_until(fd, buf, sizeof(buf), NULL, 4000) > 0);
    CHECK(strstr(buf, "RLOG_PTY_OK") != NULL
          && strstr(buf, "/dev/pts/") != NULL
          && strstr(buf, dir) != NULL);
    close(fd);

    /* B. Concurrent pipelined nc-style sessions over two simultaneous PTYs */
    int s1 = tcp_connect_loopback(port);
    int s2 = tcp_connect_loopback(port);
    CHECK(s1 >= 0 && s2 >= 0);
    const char *p1 = "tester\ns3cr3t!\necho SESS_ONE; exit\n";
    const char *p2 = "tester\ns3cr3t!\necho SESS_TWO; exit\n";
    CHECK(tcp_send_all(s1, p1, strlen(p1)));
    CHECK(tcp_send_all(s2, p2, strlen(p2)));
    (void)shutdown(s1, SHUT_WR);
    (void)shutdown(s2, SHUT_WR);
    CHECK(tcp_recv_until(s1, buf, sizeof(buf), NULL, 4000) > 0 && strstr(buf, "SESS_ONE") != NULL);
    CHECK(tcp_recv_until(s2, buf, sizeof(buf), NULL, 4000) > 0 && strstr(buf, "SESS_TWO") != NULL);
    close(s1);
    close(s2);

    /* C. Overlong username rejected (not silently truncated) */
    {
        int ofd = tcp_connect_loopback(port);
        CHECK(ofd >= 0);
        CHECK(tcp_recv_until(ofd, buf, sizeof(buf), "login: ", 3000) > 0);
        char over[80];
        memcpy(over, "tester", 6U);
        memset(over + 6U, 'x', 66U);
        over[72] = '\r';
        over[73] = '\n';
        CHECK(tcp_send_all(ofd, over, 74U));
        CHECK(tcp_recv_until(ofd, buf, sizeof(buf), "Password: ", 3000) > 0);
        CHECK(tcp_send_all(ofd, "s3cr3t!\r\n", 9U));
        CHECK(tcp_recv_until(ofd, buf, sizeof(buf), "login: ", 3000) > 0);
        CHECK(strstr(buf, "Login incorrect") != NULL);
        close(ofd);
    }

    /* D. Five sequential abrupt client disconnects in RLOG_RELAY must not leak the 4 session slots */
    for (int i = 0; i < 5; ++i) {
        int afd = tcp_connect_loopback(port);
        CHECK(afd >= 0);
        CHECK(tcp_recv_until(afd, buf, sizeof(buf), "login: ", 3000) > 0);
        CHECK(tcp_send_all(afd, "tester\ns3cr3t!\necho ABRUPT_READY\n", 33U));
        CHECK(tcp_recv_until(afd, buf, sizeof(buf), "ABRUPT_READY", 3000) > 0);
        close(afd); /* Abrupt disconnect without typing exit */
    }
    {
        int okfd = tcp_connect_loopback(port);
        CHECK(okfd >= 0);
        CHECK(tcp_send_all(okfd, "tester\ns3cr3t!\necho AFTER_ABRUPT_OK; exit\n", 42U));
        (void)shutdown(okfd, SHUT_WR);
        CHECK(tcp_recv_until(okfd, buf, sizeof(buf), NULL, 4000) > 0
              && strstr(buf, "AFTER_ABRUPT_OK") != NULL);
        close(okfd);
    }

    /* E. SIGHUP-ignoring child must not wedge daemon SIGTERM shutdown */
    int hupfd = tcp_connect_loopback(port);
    CHECK(hupfd >= 0);
    CHECK(tcp_send_all(hupfd, "tester\ns3cr3t!\ntrap '' HUP; echo HUP_ARMED; sleep 30\n", 52U));
    CHECK(tcp_recv_until(hupfd, buf, sizeof(buf), "HUP_ARMED", 3000) > 0);

    CHECK(kill(pid, SIGTERM) == 0);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    close(hupfd);
    CHECK(stat(pidf, &pst) != 0);

    (void)unlink(grf);
    (void)unlink(spf);
    (void)unlink(pwf);
    (void)rmdir(adir);
    return 0;
}

static int test_ifconfig_and_netstat(const char *dir)
{
    char pnet[256], fdev[300], ftcp[300], fudp[300], out[2048];
    const char *orig_root = nu_proc_net_root;

    snprintf(pnet, sizeof(pnet), "%s/proc_net", dir);
    snprintf(fdev, sizeof(fdev), "%s/dev", pnet);
    snprintf(ftcp, sizeof(ftcp), "%s/tcp", pnet);
    snprintf(fudp, sizeof(fudp), "%s/udp", pnet);
    CHECK(mkdir(pnet, 0755) == 0);
    CHECK(write_text_file(
        fdev,
        "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - 4 400 0 4 400\n"
        "eth0 UP 1500 52:54:00:12:34:56 10.0.2.16 255.255.255.0 10.0.2.2 10.0.2.3 fd00::15/64 fe80::56/64 11 2200 1 9 1800\n"
        "eth1 DOWN 1500 52:54:00:12:34:57 0.0.0.0 0.0.0.0 0.0.0.0 0.0.0.0 - - 0 0 0 0 0\n"
    ));
    CHECK(write_text_file(
        ftcp,
        "proto local remote state rxq txq\n"
        "tcp 0.0.0.0:8080 0.0.0.0:0 LISTEN 0 0\n"
        "tcp6 [::1]:2323 [::1]:51000 ESTABLISHED 12 0\n"
        "tcp 0.0.0.0:0 0.0.0.0:0 CLOSE 0 0\n"
    ));
    CHECK(write_text_file(
        fudp,
        "proto local remote state rxq txq\n"
        "udp 127.0.0.1:5353 0.0.0.0:0 UNCONN 0 0\n"
    ));
    nu_proc_net_root = pnet;

    /* 1. ifconfig all, named eth0, -s short, and unknown device error */
    char *av_if[] = {"ifconfig", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 1, av_if, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "lo: flags=UP,LOOPBACK,RUNNING") != NULL);
    CHECK(strstr(out, "eth0: flags=UP,BROADCAST,RUNNING  mtu 1500") != NULL);
    CHECK(strstr(out, "ether 52:54:00:12:34:56") != NULL);
    CHECK(strstr(out, "inet 10.0.2.16  netmask 255.255.255.0  gateway 10.0.2.2  dns 10.0.2.3") != NULL);
    CHECK(strstr(out, "inet6 fd00::15/64") != NULL);
    CHECK(strstr(out, "eth1:") == NULL);

    char *av_if_a[] = {"ifconfig", "-a", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 2, av_if_a, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "eth1: flags=DOWN,BROADCAST,RUNNING") != NULL);

    char *av_if_e0[] = {"ifconfig", "eth0", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 2, av_if_e0, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "eth0:") != NULL && strstr(out, "lo:") == NULL);

    char *av_if_s[] = {"ifconfig", "-s", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 2, av_if_s, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "Iface") != NULL && strstr(out, "10.0.2.16") != NULL);

    char *av_if_bad[] = {"ifconfig", "bogus0", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 2, av_if_bad, NULL, out, sizeof(out)) != 0);

    /* 2. netstat -lnt (TCP listeners only), -an (all), default (established only), -i (ifaces) */
    char *av_ns_lnt[] = {"netstat", "-lnt", NULL};
    CHECK(run_applet_io(nu_cmd_netstat, 2, av_ns_lnt, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "0.0.0.0:8080") != NULL && strstr(out, "0.0.0.0:*") != NULL && strstr(out, "LISTEN") != NULL);
    CHECK(strstr(out, "ESTABLISHED") == NULL && strstr(out, "5353") == NULL);

    char *av_ns_an[] = {"netstat", "-an", NULL};
    CHECK(run_applet_io(nu_cmd_netstat, 2, av_ns_an, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "0.0.0.0:8080") != NULL && strstr(out, "[::1]:2323") != NULL
          && strstr(out, "127.0.0.1:5353") != NULL && strstr(out, "CLOSE") != NULL);

    char *av_ns_act[] = {"netstat", "-n", NULL};
    CHECK(run_applet_io(nu_cmd_netstat, 2, av_ns_act, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "ESTABLISHED") != NULL && strstr(out, "LISTEN") == NULL && strstr(out, "CLOSE") == NULL);

    char *av_ns_extra[] = {"netstat", "--", "bogus", NULL};
    CHECK(run_applet_io(nu_cmd_netstat, 3, av_ns_extra, NULL, out, sizeof(out)) == 2);

    char *av_ns_i[] = {"netstat", "-i", NULL};
    CHECK(run_applet_io(nu_cmd_netstat, 2, av_ns_i, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "eth0") != NULL && strstr(out, "2200") != NULL);

    nu_proc_net_root = orig_root;
    (void)unlink(fdev);
    (void)unlink(ftcp);
    (void)unlink(fudp);
    (void)rmdir(pnet);
    return 0;
}

struct mock_dns_srv_arg {
    int udp_fd;
    int tcp_fd;
    bool force_tc_udp;
    bool corrupt_tcp_reply;
};

static size_t build_mock_dns_answer(const uint8_t *q, size_t qlen, bool tc_flag, uint8_t *out)
{
    if (qlen < 17U) return 0U;
    memcpy(out, q, qlen);
    out[2] = (uint8_t)(0x84U | (tc_flag ? 0x02U : 0x00U));
    out[3] = 0x80U;
    if (tc_flag) {
        /* Real mid-answer truncation: ANCOUNT=1 but answer bytes cut off! */
        out[6] = 0U;
        out[7] = 1U;
        out[qlen] = 0xc0U;
        out[qlen + 1U] = 0x0cU;
        return qlen + 2U;
    }
    uint16_t qtype = (uint16_t)(((uint16_t)q[qlen - 4U] << 8) | q[qlen - 3U]);
    size_t pos = qlen;

    if (qtype == NU_DNS_TYPE_A) {
        uint8_t rr[] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 0, 2, 2};

        out[6] = 0U; out[7] = 1U;
        memcpy(out + pos, rr, sizeof(rr));
        pos += sizeof(rr);
    } else if (qtype == NU_DNS_TYPE_TXT) {
        static const char txt[] = "micros-txt";
        uint8_t hdr[] = {0xc0, 0x0c, 0, 16, 0, 1, 0, 0, 0, 60, 0, (uint8_t)(sizeof(txt))};

        out[6] = 0U; out[7] = 1U;
        memcpy(out + pos, hdr, sizeof(hdr));
        pos += sizeof(hdr);
        out[pos++] = (uint8_t)(sizeof(txt) - 1U);
        memcpy(out + pos, txt, sizeof(txt) - 1U);
        pos += sizeof(txt) - 1U;
    } else if (qtype == NU_DNS_TYPE_MX) {
        uint8_t rr[] = {
            0xc0, 0x0c, 0, 15, 0, 1, 0, 0, 0, 60, 0, 13,
            0, 10, 4, 'm', 'a', 'i', 'l', 4, 't', 'e', 's', 't', 0
        };

        out[6] = 0U; out[7] = 1U;
        memcpy(out + pos, rr, sizeof(rr));
        pos += sizeof(rr);
    } else if (qtype == NU_DNS_TYPE_PTR) {
        uint8_t rr[] = {
            0xc0, 0x0c, 0, 12, 0, 1, 0, 0, 0, 60, 0, 11,
            4, 'p', 'e', 'e', 'r', 4, 't', 'e', 's', 't', 0
        };

        out[6] = 0U; out[7] = 1U;
        memcpy(out + pos, rr, sizeof(rr));
        pos += sizeof(rr);
    } else {
        out[3] = 0x83U; /* NXDOMAIN */
        out[6] = 0U; out[7] = 0U;
    }
    return pos;
}

static void *mock_dns_thread(void *arg)
{
    struct mock_dns_srv_arg *a = (struct mock_dns_srv_arg *)arg;
    uint8_t q[512];
    uint8_t resp[512];

    if (a->udp_fd >= 0) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        ssize_t n = recvfrom(a->udp_fd, q, sizeof(q), 0, (struct sockaddr *)&cli, &clen);

        if (n >= 17) {
            size_t rlen = build_mock_dns_answer(q, (size_t)n, a->force_tc_udp, resp);

            if (rlen > 0U) {
                (void)sendto(a->udp_fd, resp, rlen, 0, (const struct sockaddr *)&cli, clen);
            }
        }
    }
    if (a->tcp_fd >= 0) {
        int cfd = accept(a->tcp_fd, NULL, NULL);

        if (cfd >= 0) {
            uint8_t len2[2];

            if (recv(cfd, len2, 2, MSG_WAITALL) == 2) {
                uint16_t ql = (uint16_t)(((uint16_t)len2[0] << 8) | len2[1]);

                if (ql >= 17U && ql <= sizeof(q) && recv(cfd, q, ql, MSG_WAITALL) == (ssize_t)ql) {
                    size_t rlen = build_mock_dns_answer(q, ql, false, resp);

                    if (a->corrupt_tcp_reply && rlen >= 2U) {
                        resp[0] ^= 0xffU; /* Wrong QID */
                    }
                    uint8_t rlen2[2] = {(uint8_t)(rlen >> 8), (uint8_t)(rlen & 0xffU)};

                    (void)send(cfd, rlen2, 2, 0);
                    (void)send(cfd, resp, rlen, 0);
                }
            }
            (void)close(cfd);
        }
    }
    return NULL;
}

static void *mock_ntp_thread(void *arg)
{
    int fd = *(int *)arg;
    uint8_t req[64];
    struct sockaddr_in cli;
    socklen_t clen = sizeof(cli);
    ssize_t n = recvfrom(fd, req, sizeof(req), 0, (struct sockaddr *)&cli, &clen);

    if (n >= 48) {
        uint8_t resp[48];
        uint32_t ntp_sec = (uint32_t)(1797120000ULL + 2208988800ULL);

        memset(resp, 0, sizeof(resp));
        resp[0] = (0U << 6) | (4U << 3) | 4U; /* LI=0, VN=4, Mode=4 */
        resp[1] = 1U;                         /* Stratum 1 */
        memcpy(resp + 24, req + 40, 8U);      /* Echo originate timestamp */
        resp[32] = (uint8_t)(ntp_sec >> 24);
        resp[33] = (uint8_t)((ntp_sec >> 16) & 0xffU);
        resp[34] = (uint8_t)((ntp_sec >> 8) & 0xffU);
        resp[35] = (uint8_t)(ntp_sec & 0xffU);
        memcpy(resp + 40, resp + 32, 8U);
        (void)sendto(fd, resp, sizeof(resp), 0, (const struct sockaddr *)&cli, clen);
    }
    return NULL;
}

static struct timespec mock_nu_now = {1797119990, 0};
static struct timespec mock_nu_set_ts = {0, 0};
static int mock_nu_set_calls = 0;
static int mock_nu_set_err = 0;

static int mock_nu_gettime(clockid_t clk, struct timespec *tp)
{
    (void)clk;
    *tp = mock_nu_now;
    return 0;
}

static int mock_nu_settime(clockid_t clk, const struct timespec *tp)
{
    (void)clk;
    ++mock_nu_set_calls;
    if (mock_nu_set_err != 0) {
        errno = mock_nu_set_err;
        return -1;
    }
    mock_nu_set_ts = *tp;
    return 0;
}

static int test_arp_route_dig_ntpdate(const char *dir)
{
    char pnet[320];
    char farp[352];
    char froute[352];
    char out[2048];

    snprintf(pnet, sizeof(pnet), "%s/proc_net2", dir);
    snprintf(farp, sizeof(farp), "%s/arp", pnet);
    snprintf(froute, sizeof(froute), "%s/route", pnet);
    CHECK(mkdir(pnet, 0755) == 0);
    CHECK(write_text_file(
        farp,
        "IP address HW type Flags HW address Mask Device\n"
        "10.0.2.2 0x1 0x2 52:54:00:aa:bb:01 * eth0\n"
        "10.0.2.3 0x1 0x2 52:54:00:aa:bb:01 * eth0\n"
    ));
    CHECK(write_text_file(
        froute,
        "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
        "eth0 0.0.0.0 10.0.2.2 0003 0 0 100 0.0.0.0 1500 0 0\n"
        "eth0 10.0.2.0 0.0.0.0 0001 0 0 0 255.255.255.0 1500 0 0\n"
        "lo 127.0.0.0 0.0.0.0 0001 0 0 0 255.0.0.0 65536 0 0\n"
    ));

    const char *orig_root = nu_proc_net_root;
    nu_proc_net_root = pnet;

    /* 1. arp (-n, -a, host filter, invalid flag, extra operand after --) */
    {
        char *av1[] = {"arp", "-n", NULL};
        char *av2[] = {"arp", "-a", "10.0.2.2", NULL};
        char *av3[] = {"arp", "-Z", NULL};
        char *av4[] = {"arp", "--", "10.0.2.2", "extra", NULL};
        char *av5[] = {"arp", "10.0.2.2", "--", "10.0.2.3", NULL};

        CHECK(run_applet_io(nu_cmd_arp, 2, av1, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "10.0.2.2") != NULL && strstr(out, "52:54:00:aa:bb:01") != NULL
              && strstr(out, "10.0.2.3") != NULL);
        CHECK(run_applet_io(nu_cmd_arp, 3, av2, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "? (10.0.2.2) at 52:54:00:aa:bb:01 [ether] on eth0") != NULL
              && strstr(out, "10.0.2.3") == NULL);
        CHECK(run_applet_io(nu_cmd_arp, 2, av3, NULL, out, sizeof(out)) == 2);
        CHECK(run_applet_io(nu_cmd_arp, 4, av4, NULL, out, sizeof(out)) == 2);
        CHECK(run_applet_io(nu_cmd_arp, 4, av5, NULL, out, sizeof(out)) == 2);
    }

    /* 2. route (-n, extra operand) */
    {
        char *av1[] = {"route", "-n", NULL};
        char *av2[] = {"route", "badarg", NULL};

        CHECK(run_applet_io(nu_cmd_route, 2, av1, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Kernel IP routing table") != NULL
              && strstr(out, "10.0.2.2") != NULL && strstr(out, "UG") != NULL
              && strstr(out, "10.0.2.0") != NULL && strstr(out, "127.0.0.0") != NULL);
        CHECK(run_applet_io(nu_cmd_route, 2, av2, NULL, out, sizeof(out)) == 2);
    }

    nu_proc_net_root = orig_root;
    (void)unlink(farp);
    (void)unlink(froute);
    (void)rmdir(pnet);

    /* 3. DNS RFC 1035 codec unit tests (including compression pointer loop rejection) */
    {
        uint8_t q[256];
        size_t ql = nu_dns_build_query(q, sizeof(q), 0x1234U, "peer.micros.test", NU_DNS_TYPE_A);
        char rev[64];
        char name_out[128];

        CHECK(ql > 18U);
        CHECK(nu_dns_build_query(q, sizeof(q), 0x1234U, "", NU_DNS_TYPE_A) == 0U);
        CHECK(nu_dns_reverse_ipv4("10.0.2.2", rev, sizeof(rev))
              && strcmp(rev, "2.2.0.10.in-addr.arpa") == 0);
        CHECK(!nu_dns_reverse_ipv4("not-an-ip", rev, sizeof(rev)));

        /* Compression pointer cycle and RDATA rdlen mismatch must be rejected cleanly */
        uint8_t loop_pkt[16];
        memset(loop_pkt, 0, sizeof(loop_pkt));
        loop_pkt[12] = 0xc0U;
        loop_pkt[13] = 12U;
        CHECK(!nu_dns_decode_name(loop_pkt, sizeof(loop_pkt), 12U, NULL, name_out, sizeof(name_out)));
        {
            uint8_t bad_rd[64];
            struct nu_dns_resp parsed_bad;
            size_t bql = nu_dns_build_query(bad_rd, sizeof(bad_rd), 0x2222U, "a.test", NU_DNS_TYPE_CNAME);
            /* CNAME RR claiming rdlen=2 while inline name is 6 bytes (followed by trailing bytes) */
            uint8_t rr[] = {0xc0, 0x0c, 0, 5, 0, 1, 0, 0, 0, 60, 0, 2, 4, 'e', 'v', 'i', 'l', 0};

            bad_rd[2] = 0x84U; bad_rd[3] = 0x80U; bad_rd[7] = 1U;
            memcpy(bad_rd + bql, rr, sizeof(rr));
            CHECK(!nu_dns_parse_response(bad_rd, bql + sizeof(rr), 0x2222U, &parsed_bad));
        }

        /* Live loopback UDP + TC=1 TCP fallback + TXT/MX/PTR queries via nu_cmd_dig */
        int ufd = socket(AF_INET, SOCK_DGRAM, 0);
        int tfd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sa;
        socklen_t slen = sizeof(sa);

        CHECK(ufd >= 0 && tfd >= 0);
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        CHECK(bind(ufd, (struct sockaddr *)&sa, sizeof(sa)) == 0);
        CHECK(getsockname(ufd, (struct sockaddr *)&sa, &slen) == 0);
        uint16_t port = ntohs(sa.sin_port);
        CHECK(bind(tfd, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(tfd, 2) == 0);

        char port_s[16];
        snprintf(port_s, sizeof(port_s), "%u", (unsigned)port);

        /* (a) UDP TXT query */
        struct mock_dns_srv_arg arg1 = {.udp_fd = ufd, .tcp_fd = -1, .force_tc_udp = false};
        pthread_t th;
        CHECK(pthread_create(&th, NULL, mock_dns_thread, &arg1) == 0);
        char *av_txt[] = {"dig", "@127.0.0.1", "-p", port_s, "+short", "peer.micros.test", "TXT", NULL};
        CHECK(run_applet_io(nu_cmd_dig, 7, av_txt, NULL, out, sizeof(out)) == 0);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(strstr(out, "\"micros-txt\"") != NULL);

        /* (b) UDP TC=1 triggers automatic TCP retry and returns A record! */
        struct mock_dns_srv_arg arg2 = {.udp_fd = ufd, .tcp_fd = tfd, .force_tc_udp = true};
        CHECK(pthread_create(&th, NULL, mock_dns_thread, &arg2) == 0);
        char *av_tc[] = {"dig", "@127.0.0.1", "-p", port_s, "+short", "peer.micros.test", "A", NULL};
        CHECK(run_applet_io(nu_cmd_dig, 7, av_tc, NULL, out, sizeof(out)) == 0);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(strstr(out, "10.0.2.2") != NULL);

        /* (c) Direct +tcp -x reverse PTR lookup */
        struct mock_dns_srv_arg arg3 = {.udp_fd = -1, .tcp_fd = tfd, .force_tc_udp = false};
        CHECK(pthread_create(&th, NULL, mock_dns_thread, &arg3) == 0);
        char *av_ptr[] = {"dig", "@127.0.0.1", "-p", port_s, "+tcp", "+short", "-x", "10.0.2.2", NULL};
        CHECK(run_applet_io(nu_cmd_dig, 8, av_ptr, NULL, out, sizeof(out)) == 0);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(strstr(out, "peer.test") != NULL);

        /* (d) UDP TC=1 followed by corrupted TCP retry (wrong QID) must fail with exit 9! */
        struct mock_dns_srv_arg arg4 = {
            .udp_fd = ufd, .tcp_fd = tfd, .force_tc_udp = true, .corrupt_tcp_reply = true
        };
        CHECK(pthread_create(&th, NULL, mock_dns_thread, &arg4) == 0);
        CHECK(run_applet_io(nu_cmd_dig, 7, av_tc, NULL, out, sizeof(out)) == 9);
        CHECK(pthread_join(th, NULL) == 0);

        (void)close(ufd);
        (void)close(tfd);
    }

    /* 4. RFC 5905 SNTP v4 codec + live loopback UDP ntpdate (-q, step, EPERM, spoof/LI=3 rejection) */
    {
        uint8_t req[48];
        uint8_t bad_rep[48];
        struct timespec t1 = {1797119990, 0};
        struct nu_ntp_reply rep;
        int64_t off_us = 0, del_us = 0;

        CHECK(nu_ntp_build_request(req, &t1));
        CHECK((req[0] & 0x3fU) == ((4U << 3) | 3U));

        /* Spoofed originate rejected; LI=3 unsynchronized rejected; stratum=0 rejected */
        memset(bad_rep, 0, sizeof(bad_rep));
        bad_rep[0] = (0U << 6) | (4U << 3) | 4U;
        bad_rep[1] = 1U;
        CHECK(!nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));
        memcpy(bad_rep + 24, req + 40, 8U);
        bad_rep[0] = (3U << 6) | (4U << 3) | 4U; /* LI=3 */
        CHECK(!nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));
        bad_rep[0] = (0U << 6) | (4U << 3) | 4U;
        bad_rep[1] = 0U; /* Stratum 0 kiss-o'-death */
        CHECK(!nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));

        /* Invalid nonzero t2 (t2_sec=0, t2_frac=1 or pre-1970 Era 0 t2_sec=0x80000001) rejected! */
        bad_rep[1] = 1U;
        {
            uint32_t valid_t3 = (uint32_t)(1797120000ULL + 2208988800ULL);
            bad_rep[40] = (uint8_t)(valid_t3 >> 24);
            bad_rep[41] = (uint8_t)((valid_t3 >> 16) & 0xffU);
            bad_rep[42] = (uint8_t)((valid_t3 >> 8) & 0xffU);
            bad_rep[43] = (uint8_t)(valid_t3 & 0xffU);
            bad_rep[35] = 0U; bad_rep[39] = 1U; /* t2_sec=0, t2_frac=1 */
            CHECK(!nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));
            bad_rep[32] = 0x80U; bad_rep[33] = 0U; bad_rep[34] = 0U; bad_rep[35] = 1U; /* pre-1970 */
            bad_rep[39] = 0U;
            CHECK(!nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));
            /* Era 1 post-2036 timestamp (ntp_sec = 100 -> 2^32 - 2208988800 + 100 = 2085978596) */
            bad_rep[32] = 0U; bad_rep[35] = 100U;
            bad_rep[40] = 0U; bad_rep[41] = 0U; bad_rep[42] = 0U; bad_rep[43] = 100U;
            CHECK(nu_ntp_parse_reply(bad_rep, sizeof(bad_rep), req + 40, &rep));
            CHECK(rep.xmit_unix_usec == INT64_C(2085978596) * INT64_C(1000000));
        }

        /* Offset math: T1=1000, T2=2000, T3=2000, T4=1020 -> offset=+990, delay=20 */
        nu_ntp_compute_offset(1000, 2000, 2000, 1020, &off_us, &del_us);
        CHECK(off_us == 990 && del_us == 20);

        int (*orig_get)(clockid_t, struct timespec *) = nu_clock_gettime_fn;
        int (*orig_set)(clockid_t, const struct timespec *) = nu_clock_settime_fn;

        nu_clock_gettime_fn = mock_nu_gettime;
        nu_clock_settime_fn = mock_nu_settime;

        int nfd = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in nsa;
        socklen_t nlen = sizeof(nsa);

        CHECK(nfd >= 0);
        memset(&nsa, 0, sizeof(nsa));
        nsa.sin_family = AF_INET;
        nsa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(nfd, (struct sockaddr *)&nsa, sizeof(nsa)) == 0);
        CHECK(getsockname(nfd, (struct sockaddr *)&nsa, &nlen) == 0);
        char nport[16];
        snprintf(nport, sizeof(nport), "%u", (unsigned)ntohs(nsa.sin_port));

        /* (a) Query-only (-q) does NOT call clock_settime */
        pthread_t th;
        mock_nu_set_calls = 0; mock_nu_set_err = 0;
        CHECK(pthread_create(&th, NULL, mock_ntp_thread, &nfd) == 0);
        char *av_q[] = {"ntpdate", "-q", "-p", nport, "127.0.0.1", NULL};
        CHECK(run_applet_io(nu_cmd_ntpdate, 5, av_q, NULL, out, sizeof(out)) == 0);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(mock_nu_set_calls == 0 && strstr(out, "stratum 1, offset +10.000000") != NULL);

        /* (b) Step mode calls clock_settime with 1797120000 */
        mock_nu_set_calls = 0; mock_nu_set_err = 0; mock_nu_set_ts.tv_sec = 0;
        CHECK(pthread_create(&th, NULL, mock_ntp_thread, &nfd) == 0);
        char *av_s[] = {"ntpdate", "-p", nport, "127.0.0.1", NULL};
        CHECK(run_applet_io(nu_cmd_ntpdate, 4, av_s, NULL, out, sizeof(out)) == 0);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(mock_nu_set_calls == 1 && mock_nu_set_ts.tv_sec == (time_t)1797120000
              && strstr(out, "(stepped)") != NULL);

        /* (c) EPERM from clock_settime returns exit 1 */
        mock_nu_set_calls = 0; mock_nu_set_err = EPERM;
        CHECK(pthread_create(&th, NULL, mock_ntp_thread, &nfd) == 0);
        CHECK(run_applet_io(nu_cmd_ntpdate, 4, av_s, NULL, out, sizeof(out)) == 1);
        CHECK(pthread_join(th, NULL) == 0);
        CHECK(mock_nu_set_calls == 1);

        (void)close(nfd);
        nu_clock_gettime_fn = orig_get;
        nu_clock_settime_fn = orig_set;
    }
    return 0;
}

static bool read_file_str(const char *path, char *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return false;
    size_t n = fread(buf, 1U, cap - 1U, fp);
    (void)fclose(fp);
    buf[n] = '\0';
    return true;
}

static int test_stage_n5_fwctl_and_net_ctl(const char *dir)
{
    char pnet[300], ffw[340], fct[340], fctl[340], farp[340], out[2048], ctl_got[256];

    snprintf(pnet, sizeof(pnet), "%s/proc_net_n5", dir);
    snprintf(ffw, sizeof(ffw), "%s/fw", pnet);
    snprintf(fct, sizeof(fct), "%s/conntrack", pnet);
    snprintf(fctl, sizeof(fctl), "%s/ctl", pnet);
    snprintf(farp, sizeof(farp), "%s/arp", pnet);
    CHECK(mkdir(pnet, 0755) == 0);

    CHECK(write_text_file(
        ffw,
        "fw enabled=1 in_policy=drop out_policy=allow skip_lo=1 rules=1 conntrack=1 "
        "in_def_pkts=2 in_def_bytes=120 out_def_pkts=5 out_def_bytes=400 reject_sent=1\n"
        "id dir action af proto iface src dst sport dport flags pkts bytes\n"
        "1 in allow ipv4 tcp eth0 10.0.2.0/24 any any 8080:8080 syn 3 180\n"
    ));
    CHECK(write_text_file(
        fct,
        "id af proto state iface orig reply ttl_ms pkts bytes\n"
        "1 ipv4 tcp ESTABLISHED eth0 10.0.2.16:49152 10.0.2.2:8080 299000 6 420\n"
    ));
    CHECK(write_text_file(
        farp,
        "IP address HW type Flags HW address Mask Device\n"
        "10.0.2.99 0x1 0x6 52:54:00:aa:bb:cc * eth0\n"
    ));

    const char *orig_root = nu_proc_net_root;
    nu_proc_net_root = pnet;

    /* 1. fwctl status & conntrack list */
    {
        char *av1[] = {"fwctl", "status", NULL};
        char *av2[] = {"fwctl", "conntrack", NULL};

        CHECK(run_applet_io(nu_cmd_fwctl, 2, av1, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "firewall: enabled (in=drop, out=allow, skip-lo=on)") != NULL);
        CHECK(strstr(out, "10.0.2.0/24") != NULL && strstr(out, "8080:8080") != NULL);
        CHECK(run_applet_io(nu_cmd_fwctl, 2, av2, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "ESTABLISHED") != NULL && strstr(out, "10.0.2.2:8080") != NULL);
    }

    /* 2. fwctl mutations emit canonical /proc/net/ctl commands */
    {
        char *av_en[] = {"fwctl", "enable", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 2, av_en, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got)) && strcmp(ctl_got, "fw enable\n") == 0);

        char *av_pol[] = {"fwctl", "policy", "in", "reject", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 4, av_pol, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got)) && strcmp(ctl_got, "fw policy in reject\n") == 0);

        char *av_add[] = {"fwctl", "add", "in", "allow", "ipv4", "tcp", "iface", "eth0", "src", "10.0.2.0/24", "dport", "8080", "syn", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 13, av_add, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "fw add 0 in allow ipv4 tcp eth0 10.0.2.0/24 any any 8080 syn\n") == 0);

        char *av_ins[] = {"fwctl", "insert", "1", "out", "drop", "udp", "dport", "53", "nostate", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 9, av_ins, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "fw add 1 out drop any udp any any any any 53 nostate\n") == 0);

        char *av_del[] = {"fwctl", "del", "2", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 3, av_del, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got)) && strcmp(ctl_got, "fw del 2\n") == 0);

        char *av_ctfl[] = {"fwctl", "conntrack", "flush", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 3, av_ctfl, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got)) && strcmp(ctl_got, "fw ct-flush\n") == 0);

        char *av_bad[] = {"fwctl", "policy", "sideways", "drop", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 4, av_bad, NULL, out, sizeof(out)) == 2);
    }

    /* 3. ifconfig, route, and arp mutations + CM flag rendering */
    {
        char *av_if[] = {"ifconfig", "eth0", "10.0.2.20", "netmask", "255.255.255.0", "mtu", "1400", "up", NULL};
        CHECK(run_applet_io(nu_cmd_ifconfig, 8, av_if, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "iface eth0 addr 10.0.2.20 mask 255.255.255.0 mtu 1400 up\n") == 0);

        char *av_ra[] = {"route", "add", "-net", "192.168.50.0/24", "gw", "10.0.2.2", "metric", "20", NULL};
        CHECK(run_applet_io(nu_cmd_route, 8, av_ra, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "route add 192.168.50.0 255.255.255.0 10.0.2.2 20 any\n") == 0);

        char *av_rd[] = {"route", "del", "-host", "192.168.50.42", NULL};
        CHECK(run_applet_io(nu_cmd_route, 4, av_rd, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "route del 192.168.50.42 255.255.255.255\n") == 0);

        char *av_as[] = {"arp", "-s", "10.0.2.99", "52:54:00:aa:bb:cc", NULL};
        CHECK(run_applet_io(nu_cmd_arp, 4, av_as, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "arp set 10.0.2.99 52:54:00:aa:bb:cc\n") == 0);

        char *av_ad[] = {"arp", "-d", "10.0.2.99", NULL};
        CHECK(run_applet_io(nu_cmd_arp, 3, av_ad, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "arp del 10.0.2.99\n") == 0);

        char *av_an[] = {"arp", "-n", NULL};
        CHECK(run_applet_io(nu_cmd_arp, 2, av_an, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "CM") != NULL);

        /* Review regression: reject whitespace/empty/overlong command-token injection across all 4 CLI tools */
        char *inj_if[] = {"ifconfig", "eth0", "mtu", "1400 down", NULL};
        CHECK(run_applet_io(nu_cmd_ifconfig, 4, inj_if, NULL, out, sizeof(out)) == 2);
        char *inj_arp1[] = {"arp", "-s", "10.0.2.99 52:54:00:aa:bb:cc", "", NULL};
        CHECK(run_applet_io(nu_cmd_arp, 4, inj_arp1, NULL, out, sizeof(out)) == 2);
        char long_ip[120];
        memset(long_ip, '1', sizeof(long_ip) - 1U);
        long_ip[sizeof(long_ip) - 1U] = '\0';
        char *inj_arp2[] = {"arp", "-d", long_ip, NULL};
        CHECK(run_applet_io(nu_cmd_arp, 3, inj_arp2, NULL, out, sizeof(out)) == 2);
        char *inj_rt[] = {"route", "del", "-net", "10.0.2.0", "netmask", "255.255.255.0 10.0.2.2", NULL};
        CHECK(run_applet_io(nu_cmd_route, 6, inj_rt, NULL, out, sizeof(out)) == 2);
        char *inj_fw[] = {"fwctl", "add", "in", "allow", "iface", "", "src", "eth0 10.0.2.0/24", NULL};
        CHECK(run_applet_io(nu_cmd_fwctl, 8, inj_fw, NULL, out, sizeof(out)) == 2);
    }

    nu_proc_net_root = orig_root;
    (void)unlink(ffw);
    (void)unlink(fct);
    (void)unlink(fctl);
    (void)unlink(farp);
    (void)rmdir(pnet);
    return 0;
}

static int test_stage_n9_wg_cli(const char *dir)
{
    char pnet[256], fwg[300], fctl[300], fconf[300], fkey[300];
    char out[4096], ctl_got[512];

    snprintf(pnet, sizeof(pnet), "%s/pnet_wg", dir);
    CHECK(mkdir(pnet, 0755) == 0);
    snprintf(fwg, sizeof(fwg), "%s/wg", pnet);
    snprintf(fctl, sizeof(fctl), "%s/ctl", pnet);
    snprintf(fconf, sizeof(fconf), "%s/wg0.conf", dir);
    snprintf(fkey, sizeof(fkey), "%s/priv.key", dir);

    const char *orig_root = nu_proc_net_root;

    nu_proc_net_root = pnet;

    /* 1. wg genkey, genpsk, and deterministic RFC 7748 wg pubkey */
    {
        char *av_gk[] = {"wg", "genkey", NULL};
        CHECK(run_applet_io(nu_cmd_wg, 2, av_gk, NULL, out, sizeof(out)) == 0);
        CHECK(strlen(out) == 45U && out[43] == '=' && out[44] == '\n');

        char *av_gp[] = {"wg", "genpsk", NULL};
        CHECK(run_applet_io(nu_cmd_wg, 2, av_gp, NULL, out, sizeof(out)) == 0);
        CHECK(strlen(out) == 45U && out[43] == '=' && out[44] == '\n');

        char *av_pk[] = {"wg", "pubkey", NULL};
        CHECK(run_applet_io(nu_cmd_wg, 2, av_pk, "dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=\n", out, sizeof(out)) == 0);
        CHECK(strcmp(out, "hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=\n") == 0);

        CHECK(run_applet_io(nu_cmd_wg, 2, av_pk, "badkey\n", out, sizeof(out)) == 1);
    }

    /* 2. wg show renders /proc/net/wg cleanly */
    {
        CHECK(write_text_file(
            fwg,
            "wg0 UP port=51820 mtu=1420 pub=hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo= "
            "ipv4=10.200.0.2 mask=255.255.255.0 ipv6=fd10:200::2/64 peers=1 rx_pkts=4 rx_bytes=320 "
            "tx_pkts=5 tx_bytes=400 rx_drops=0 handshakes=1 replay_drops=0 ckr_drops=0\n"
            "peer 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08= endpoint=10.0.2.2:51820 psk=yes "
            "session=up keepalive=25 handshake_ms=1234 rx_bytes=320 tx_bytes=400 rx_pkts=4 tx_pkts=5 "
            "allowed=10.200.0.0/24,fd10:200::/64\n"
        ));
        char *av_sh[] = {"wg", "show", "wg0", NULL};
        CHECK(run_applet_io(nu_cmd_wg, 3, av_sh, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "interface: wg0") != NULL);
        CHECK(strstr(out, "public key: hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=") != NULL);
        CHECK(strstr(out, "preshared key: (hidden)") != NULL);
        CHECK(strstr(out, "endpoint: 10.0.2.2:51820") != NULL);
        CHECK(strstr(out, "latest handshake: 1234 ms (active)") != NULL);
        CHECK(strstr(out, "persistent keepalive: every 25 seconds") != NULL);
    }

    /* 3. wg set & wg setconf emit valid /proc/net/ctl commands */
    {
        CHECK(write_text_file(fkey, "dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=\n"));
        char *av_sp[] = {"wg", "set", "wg0", "listen-port", "51821", NULL};
        CHECK(run_applet_io(nu_cmd_wg, 5, av_sp, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "wg iface port 51821\n") == 0);

        char *av_sk[] = {"wg", "set", "wg0", "private-key", fkey, NULL};
        CHECK(run_applet_io(nu_cmd_wg, 5, av_sk, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "wg iface privkey dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=\n") == 0);

        CHECK(write_text_file(
            fconf,
            "[Interface]\n"
            "PrivateKey = dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=\n"
            "ListenPort = 51820\n"
            "Address = 10.200.0.2/24, fd10:200::2/64\n"
            "MTU = 1420\n\n"
            "[Peer]\n"
            "PublicKey = 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=\n"
            "PresharedKey = WlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlo=\n"
            "Endpoint = 10.0.2.2:51820\n"
            "AllowedIPs = 10.200.0.0/24, fd10:200::/64\n"
            "PersistentKeepalive = 25\n"
        ));
        char *av_sc[] = {"wg", "setconf", "wg0", fconf, NULL};
        CHECK(run_applet_io(nu_cmd_wg, 4, av_sc, NULL, out, sizeof(out)) == 0);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got))
              && strcmp(ctl_got, "iface wg0 up\n") == 0);

        /* Review regression F2: overlong 200-char endpoint + keepalive must not overflow stack */
        char long_ep[210];

        memset(long_ep, 'a', 200U);
        long_ep[200] = '\0';
        char *av_ovf[] = {
            "wg", "set", "wg0", "peer", "3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=",
            "endpoint", long_ep, "persistent-keepalive", "25", NULL
        };
        CHECK(run_applet_io(nu_cmd_wg, 9, av_ovf, NULL, out, sizeof(out)) == 2);

        /* Review regression F9: bad preshared-key path fails BEFORE writing peer to /proc/net/ctl */
        CHECK(write_text_file(fctl, "SENTINEL\n"));
        char *av_bpsk[] = {
            "wg", "set", "wg0", "peer", "3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=",
            "preshared-key", "/nonexistent/micros_wg_psk.key", NULL
        };
        CHECK(run_applet_io(nu_cmd_wg, 7, av_bpsk, NULL, out, sizeof(out)) == 1);
        CHECK(read_file_str(fctl, ctl_got, sizeof(ctl_got)) && strcmp(ctl_got, "SENTINEL\n") == 0);

        /* Review regression F9: overlong config line & AllowedIPs field overflow rejected (no silent truncation) */
        char big_line[300];

        memset(big_line, 'x', 280U);
        big_line[280] = '\n';
        big_line[281] = '\0';
        CHECK(write_text_file(fconf, big_line));
        CHECK(run_applet_io(nu_cmd_wg, 4, av_sc, NULL, out, sizeof(out)) == 2);

        CHECK(write_text_file(
            fconf,
            "[Peer]\n"
            "PublicKey = 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=\n"
            "AllowedIPs = 10.1.0.0/24,10.2.0.0/24,10.3.0.0/24,10.4.0.0/24,10.5.0.0/24,10.6.0.0/24,10.7.0.0/24,10.8.0.0/24\n"
            "AllowedIPs = 10.9.0.0/24,10.10.0.0/24,10.11.0.0/24,10.12.0.0/24,10.13.0.0/24,10.14.0.0/24,10.15.0.0/24,10.16.0.0/24\n"
        ));
        CHECK(run_applet_io(nu_cmd_wg, 4, av_sc, NULL, out, sizeof(out)) == 2);
    }

    nu_proc_net_root = orig_root;
    (void)unlink(fwg);
    (void)unlink(fctl);
    (void)unlink(fconf);
    (void)unlink(fkey);
    (void)rmdir(pnet);
    return 0;
}

static int mock_nu_setns_id = -1;
static int mock_nu_setns_type = 0;
static char mock_nu_exec_cmd[64];

static int mock_nu_setns(int ns_id, int nstype)
{
    mock_nu_setns_id = ns_id;
    mock_nu_setns_type = nstype;
    return 0;
}

static int mock_nu_execvp(const char *file, char *const argv[])
{
    (void)argv;
    (void)snprintf(mock_nu_exec_cmd, sizeof(mock_nu_exec_cmd), "%s", file);
    errno = ENOENT;
    return -1;
}

static int test_stage_n14_ip_cli(const char *dir)
{
    char pnet[256], fdev[300], frt[300], fnns[300], fnat[300], fctl[300];
    char out[2048], ctl[256];

    snprintf(pnet, sizeof(pnet), "%s/pnet_ip", dir);
    CHECK(mkdir(pnet, 0755) == 0);
    snprintf(fdev, sizeof(fdev), "%s/dev", pnet);
    snprintf(frt, sizeof(frt), "%s/route", pnet);
    snprintf(fnns, sizeof(fnns), "%s/netns", pnet);
    snprintf(fnat, sizeof(fnat), "%s/nat", pnet);
    snprintf(fctl, sizeof(fctl), "%s/ctl", pnet);

    CHECK(write_text_file(
        fdev,
        "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        "lo UP 65536 00:00:00:00:00:00 127.0.0.1 255.0.0.0 0.0.0.0 0.0.0.0 ::1/128 - 1 2 0 1 2\n"
        "veth0 UP 1500 02:4d:49:56:00:10 10.201.1.1 255.255.255.0 0.0.0.0 0.0.0.0 fd01:1::1/64 fe80::1/64 5 500 0 5 500\n"
    ));
    CHECK(write_text_file(
        frt,
        "Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT\n"
        "eth0 0.0.0.0 10.201.1.1 0003 0 0 100 0.0.0.0 1500 0 0\n"
    ));
    CHECK(write_text_file(fnns, "ns id=0 ifaces=4 sockets=0 routes=2 lo_rx=0 lo_tx=0\n"));
    CHECK(write_text_file(fnat, "nat ip_forward=1 masquerade=1 fwd_pkts=2 fwd_bytes=128 fwd_drops=0 snat_pkts=2 dnat_pkts=0 nat_drops=0\n"));

    const char *orig_root = nu_proc_net_root;
    nu_proc_net_root = pnet;

    char *av_l[] = {"ip", "link", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_l, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "veth0: <UP> mtu 1500") != NULL);

    char *av_a[] = {"ip", "addr", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_a, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "inet 10.201.1.1/24") != NULL && strstr(out, "inet6 fd01:1::1/64") != NULL);

    char *av_r[] = {"ip", "route", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_r, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "default via 10.201.1.1 dev eth0 metric 100") != NULL);

    char *av_n[] = {"ip", "netns", "list", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_n, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "ns id=0 ") != NULL);

    char *av_ns[] = {"ip", "nat", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_ns, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "ip_forward=1 masquerade=1") != NULL);

    /* Control commands emit exact /proc/net/ctl lines */
    char *av_add[] = {"ip", "link", "add", "veth0", "type", "veth", "peer", "name", "eth0", "netns", "1", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 11, av_add, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth add veth0 eth0 netns 1\n") == 0);

    char *av_aa[] = {"ip", "addr", "add", "10.201.1.2/24", "dev", "eth0", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_aa, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "iface eth0 addr 10.201.1.2 mask 255.255.255.0\n") == 0);

    char *av_aa6[] = {"ip", "addr", "add", "fd01:1::2/64", "dev", "eth0", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_aa6, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth set eth0 ip6 fd01:1::2/64\n") == 0);

    char *av_ls[] = {"ip", "link", "set", "eth0", "up", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 5, av_ls, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "iface eth0 up\n") == 0);

    char *av_ra[] = {"ip", "route", "add", "default", "via", "10.201.1.1", "dev", "eth0", "metric", "100", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 10, av_ra, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "route add 0.0.0.0 0.0.0.0 10.201.1.1 100 eth0\n") == 0);

    char *av_dn[] = {"ip", "nat", "dnat", "add", "tcp", "18080", "10.201.1.2:8080", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 7, av_dn, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "nat dnat add tcp 18080 10.201.1.2:8080\n") == 0);

    /* Oversized control command must fail with rc=2 without truncating /proc/net/ctl */
    char long_dev[260];
    memset(long_dev, 'x', sizeof(long_dev) - 1U);
    long_dev[sizeof(long_dev) - 1U] = '\0';
    char *av_long[] = {"ip", "link", "del", long_dev, NULL};
    CHECK(run_applet_io(nu_cmd_ip, 4, av_long, NULL, out, sizeof(out)) == 2);

    /* Pass 2 regression: container veth named "wg0" in ns=1 must NOT hijack host (ns=0) "ip addr add ... dev wg0"! */
    CHECK(write_text_file(
        fnns,
        "ns id=0 sockets=1 routes=2 veths=1\n"
        "ns id=1 sockets=0 routes=1 veths=1\n"
        "veth slot=0 name=veth0 ns=0 peer=1 peer_ns=1 state=UP mtu=1500 ipv4=10.201.1.1/24 ipv6=-\n"
        "veth slot=1 name=wg0 ns=1 peer=0 peer_ns=0 state=UP mtu=1500 ipv4=10.201.1.2/24 ipv6=-\n"
    ));
    char *av_wg_host[] = {"ip", "addr", "add", "fd00::1/64", "dev", "wg0", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_wg_host, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "wg ipv6 fd00::1/64\n") == 0);

    CHECK(write_text_file(
        fnns,
        "ns id=1 sockets=0 routes=1 veths=1\n"
        "veth slot=1 name=wg0 ns=1 peer=0 peer_ns=0 state=UP mtu=1500 ipv4=10.201.1.2/24 ipv6=-\n"
    ));
    CHECK(run_applet_io(nu_cmd_ip, 6, av_wg_host, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth set wg0 ip6 fd00::1/64\n") == 0);

    /* Consistency regressions:
     * (1) ip route add without explicit dev emits "any" (namespace-aware default)
     * (2) ip netns exec <id> <cmd> invokes setns(id, CLONE_NEWNET) + execvp
     * (3) ifconfig renders container veth named "wg0" (non-zero MAC) as BROADCAST Ethernet, not POINTOPOINT */
    char *av_ra_any[] = {"ip", "route", "add", "default", "via", "10.201.1.1", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_ra_any, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl))
          && strcmp(ctl, "route add 0.0.0.0 0.0.0.0 10.201.1.1 0 any\n") == 0);

    int (*orig_setns)(int, int) = nu_setns_fn;
    int (*orig_execvp)(const char *, char *const[]) = nu_execvp_fn;
    nu_setns_fn = mock_nu_setns;
    nu_execvp_fn = mock_nu_execvp;
    mock_nu_setns_id = -1;
    mock_nu_setns_type = 0;
    mock_nu_exec_cmd[0] = '\0';
    char *av_exec[] = {"ip", "netns", "exec", "1", "/bin/true", NULL};
    CHECK(nu_cmd_ip(5, av_exec) == 127);
    CHECK(mock_nu_setns_id == 1 && mock_nu_setns_type == 0x40000000
          && strcmp(mock_nu_exec_cmd, "/bin/true") == 0);
    char *av_exec_bad[] = {"ip", "netns", "exec", "9", "/bin/true", NULL};
    CHECK(nu_cmd_ip(5, av_exec_bad) == 2);
    nu_setns_fn = orig_setns;
    nu_execvp_fn = orig_execvp;

    CHECK(write_text_file(
        fdev,
        "iface state mtu mac ipv4 netmask gw dns ipv6_global ipv6_ll rx_pkts rx_bytes rx_drops tx_pkts tx_bytes\n"
        "wg0 UP 1500 02:00:00:00:00:09 10.201.1.2 255.255.255.0 0.0.0.0 0.0.0.0 - - 0 0 0 0 0\n"
    ));
    char *av_if_veth_wg[] = {"ifconfig", "wg0", NULL};
    CHECK(run_applet_io(nu_cmd_ifconfig, 2, av_if_veth_wg, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "BROADCAST,RUNNING") != NULL && strstr(out, "ether 02:00:00:00:00:09") != NULL
          && strstr(out, "POINTOPOINT") == NULL);

    /* ADR-0255: ip bridge, ip link add/del type bridge, master/nomaster, ip -6 route, ip nat forward6. */
    char fbr[256], fr6[256];
    (void)snprintf(fbr, sizeof(fbr), "%s/bridge", pnet);
    (void)snprintf(fr6, sizeof(fr6), "%s/ipv6_route", pnet);
    CHECK(write_text_file(
        fnns,
        "ns id=0 sockets=0 routes=2 veths=1\n"
        "veth slot=0 name=veth1 ns=0 peer=1 peer_ns=1 state=UP mtu=1500 ipv4=10.201.1.1/24 ipv6=-\n"
    ));
    CHECK(write_text_file(
        fbr,
        "bridge slot=0 name=br0 ns=0 state=UP mtu=1500 mac=02:4d:49:42:00:30 ip=10.202.0.1/24 ip6=fd02::1/64 ports=2 fdb=2 fdb_hits=5 floods=1 rx=0/0 tx=0/0 drops=0\n"
        "bridge slot=1 name=veth1 ns=1 state=UP mtu=1500 mac=02:4d:49:42:00:31 ip=- ip6=- ports=0 fdb=0 fdb_hits=0 floods=0 rx=0/0 tx=0/0 drops=0\n"
    ));
    CHECK(write_text_file(
        fr6,
        "Iface Dest Prefix Gateway Flags Use Metric MTU\n"
        "eth0 :: 0 fd01:1::1 0003 0 100 1500\n"
        "br0 fd02:: 64 :: 0001 0 0 1500\n"
    ));

    char *av_br_add[] = {"ip", "link", "add", "br0", "type", "bridge", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_br_add, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "bridge add br0\n") == 0);

    char *av_br_m[] = {"ip", "link", "set", "veth1", "master", "br0", "up", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 7, av_br_m, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth set veth1 master br0 up\n") == 0);

    char *av_br_nm[] = {"ip", "link", "set", "veth1", "nomaster", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 5, av_br_nm, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth set veth1 nomaster\n") == 0);

    char *av_br_a6[] = {"ip", "addr", "add", "fd02::1/64", "dev", "br0", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_br_a6, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "bridge set br0 ip6 fd02::1/64\n") == 0);

    char *av_br_sh[] = {"ip", "bridge", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 3, av_br_sh, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "name=br0") != NULL && strstr(out, "fdb_hits=5") != NULL);

    char *av_br_del[] = {"ip", "link", "del", "br0", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 4, av_br_del, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "bridge del br0\n") == 0);

    /* Finding 8 regression: foreign-ns bridge named "veth1" (ns=1) must NOT hijack host netns 0 veth1! */
    char *av_v1_del[] = {"ip", "link", "del", "veth1", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 4, av_v1_del, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth del veth1\n") == 0);
    char *av_v1_a6[] = {"ip", "addr", "add", "fd02::9/64", "dev", "veth1", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 6, av_v1_a6, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "veth set veth1 ip6 fd02::9/64\n") == 0);

    char *av_r6_sh[] = {"ip", "-6", "route", "show", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 4, av_r6_sh, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "default via fd01:1::1 dev eth0 metric 100") != NULL
          && strstr(out, "fd02::/64 dev br0 metric 0") != NULL);

    char *av_r6_add[] = {"ip", "-6", "route", "add", "default", "via", "fd01:1::1", "dev", "eth0", "metric", "50", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 11, av_r6_add, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "route6 add default fd01:1::1 50 eth0\n") == 0);

    char *av_r6_del[] = {"ip", "-6", "route", "del", "default", "via", "fd01:1::1", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 7, av_r6_del, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "route6 del default fd01:1::1\n") == 0);

    char *av_f6[] = {"ip", "nat", "forward6", "on", NULL};
    CHECK(run_applet_io(nu_cmd_ip, 4, av_f6, NULL, out, sizeof(out)) == 0);
    CHECK(read_file_str(fctl, ctl, sizeof(ctl)) && strcmp(ctl, "nat forward6 on\n") == 0);

    nu_proc_net_root = orig_root;
    (void)unlink(fdev); (void)unlink(frt); (void)unlink(fnns); (void)unlink(fnat); (void)unlink(fctl);
    (void)unlink(fbr); (void)unlink(fr6);
    (void)rmdir(pnet);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_nu_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_protocol_cores() != 0) rc = 1;
    else if (test_daemon_cores() != 0) rc = 1;
    else if (test_live_loopback_applets(dir) != 0) rc = 1;
    else if (test_live_httpd(dir) != 0) rc = 1;
    else if (test_live_rlogind(dir) != 0) rc = 1;
    else if (test_ifconfig_and_netstat(dir) != 0) rc = 1;
    else if (test_arp_route_dig_ntpdate(dir) != 0) rc = 1;
    else if (test_stage_n5_fwctl_and_net_ctl(dir) != 0) rc = 1;
    else if (test_stage_n9_wg_cli(dir) != 0) rc = 1;
    else if (test_stage_n14_ip_cli(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_net_utils_test: PASS\n");
    return 0;
}
