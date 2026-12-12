#include "user/posix_net_utils/nu_core.h"
#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static bool nu_write_all_fd(int fd, const uint8_t *buf, size_t len)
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

static bool nu_send_all_sock(int sock, const uint8_t *buf, size_t len)
{
    size_t off = 0U;
    while (off < len) {
        ssize_t w = send(sock, buf + off, len - off, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static int nu_connect_host_port(
    int family,
    int socktype,
    const char *host,
    const char *port,
    const char *prog
)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = socktype;

    int gai = getaddrinfo(host, port, &hints, &res);
    if (gai != 0 || res == NULL) {
        (void)fprintf(stderr, "%s: resolve %s:%s failed: %s\n", prog, host, port, gai_strerror(gai));
        return -1;
    }

    int sock = -1;
    int last_err = EAFNOSUPPORT;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) continue;
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last_err = errno;
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            sock = fd;
            break;
        }
        last_err = errno;
        (void)close(fd);
    }
    freeaddrinfo(res);
    if (sock < 0) {
        (void)fprintf(stderr, "%s: connect %s:%s failed: %s\n", prog, host, port, strerror(last_err));
    }
    return sock;
}

static int nu_relay_tcp(int sock, uint32_t timeout_s)
{
    uint8_t *buf = (uint8_t *)malloc(2048U);
    if (buf == NULL) {
        return 1;
    }
    bool stdin_open = (sock != STDIN_FILENO);
    bool sock_open = true;
    int poll_ms = timeout_s > 0U ? (int)(timeout_s * 1000U) : -1;
    int rc = 0;

    if (!stdin_open) {
        (void)shutdown(sock, SHUT_WR);
    }

    while (sock_open) {
        struct pollfd pfds[2];
        nfds_t nfds = 0U;
        int idx_in = -1;
        int idx_sock = -1;

        if (stdin_open) {
            idx_in = (int)nfds;
            pfds[nfds++] = (struct pollfd){.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        }
        idx_sock = (int)nfds;
        pfds[nfds++] = (struct pollfd){.fd = sock, .events = POLLIN, .revents = 0};

        int pr = poll(pfds, nfds, poll_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = 1;
            break;
        }
        if (pr == 0) {
            break;
        }

        if (idx_in >= 0) {
            short ev = pfds[idx_in].revents;
            if ((ev & POLLNVAL) != 0) {
                stdin_open = false;
                (void)shutdown(sock, SHUT_WR);
            } else if ((ev & (POLLIN | POLLHUP | POLLERR)) != 0) {
                ssize_t got = read(STDIN_FILENO, buf, 2048U);
                if (got < 0) {
                    if (errno != EINTR) {
                        rc = 1;
                        break;
                    }
                } else if (got == 0) {
                    stdin_open = false;
                    (void)shutdown(sock, SHUT_WR);
                } else if (!nu_send_all_sock(sock, buf, (size_t)got)) {
                    rc = 1;
                    break;
                }
            }
        }
        if (idx_sock >= 0) {
            short ev = pfds[idx_sock].revents;
            if ((ev & POLLNVAL) != 0) {
                rc = 1;
                break;
            }
            if ((ev & (POLLIN | POLLHUP | POLLERR)) != 0) {
                ssize_t got = recv(sock, buf, 2048U, 0);
                if (got < 0) {
                    if (errno != EINTR) {
                        rc = 1;
                        break;
                    }
                } else if (got == 0) {
                    sock_open = false;
                } else if (!nu_write_all_fd(STDOUT_FILENO, buf, (size_t)got)) {
                    rc = 1;
                    break;
                }
            }
        }
    }
    free(buf);
    return rc;
}

int nu_cmd_nc(int argc, char **argv)
{
    int family = AF_UNSPEC;
    bool opt_udp = false;
    bool opt_listen = false;
    bool end_opts = false;
    uint32_t timeout_s = 3U;
    const char *pos[2] = {NULL, NULL};
    int pos_cnt = 0;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "-4") == 0) family = AF_INET;
            else if (strcmp(a, "-6") == 0) family = AF_INET6;
            else if (strcmp(a, "-u") == 0) opt_udp = true;
            else if (strcmp(a, "-l") == 0) opt_listen = true;
            else if (strcmp(a, "-w") == 0) {
                if (i + 1 >= argc || !nu_parse_u32_range(argv[++i], 1U, 300U, &timeout_s)) {
                    (void)fprintf(stderr, "nc: invalid -w timeout\n");
                    return 1;
                }
            } else {
                (void)fprintf(stderr, "nc: unknown option '%s'\n", a);
                return 1;
            }
        } else if (pos_cnt < 2) {
            pos[pos_cnt++] = a;
        } else {
            (void)fprintf(stderr, "nc: too many arguments\n");
            return 1;
        }
    }

    const char *host = NULL;
    const char *port = NULL;
    if (opt_listen) {
        if (pos_cnt == 1) {
            port = pos[0];
        } else if (pos_cnt == 2) {
            host = pos[0];
            port = pos[1];
        } else {
            (void)fprintf(stderr, "usage: nc [-4|-6] [-u] [-l] [-w sec] [host] port\n");
            return 1;
        }
    } else {
        if (pos_cnt != 2) {
            (void)fprintf(stderr, "usage: nc [-4|-6] [-u] [-l] [-w sec] [host] port\n");
            return 1;
        }
        host = pos[0];
        port = pos[1];
    }

    uint32_t port_num = 0U;
    if (!nu_parse_u32_range(port, 1U, 65535U, &port_num)) {
        (void)fprintf(stderr, "nc: invalid port '%s'\n", port);
        return 1;
    }

    int socktype = opt_udp ? SOCK_DGRAM : SOCK_STREAM;
    if (opt_listen) {
        struct addrinfo hints;
        struct addrinfo *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = (family == AF_UNSPEC && host == NULL) ? AF_INET : family;
        hints.ai_socktype = socktype;
        hints.ai_flags = AI_PASSIVE;

        int gai = getaddrinfo(host, port, &hints, &res);
        if (gai != 0 || res == NULL) {
            (void)fprintf(stderr, "nc: bind resolve failed: %s\n", gai_strerror(gai));
            return 1;
        }
        int lfd = -1;
        int last_err = EAFNOSUPPORT;
        int one = 1;
        for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
            if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6) continue;
            int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0) {
                last_err = errno;
                continue;
            }
            if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof(one)) == 0
                && bind(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
                lfd = fd;
                break;
            }
            last_err = errno;
            (void)close(fd);
        }
        freeaddrinfo(res);
        if (lfd < 0) {
            (void)fprintf(stderr, "nc: bind failed: %s\n", strerror(last_err));
            return 1;
        }

        if (!opt_udp) {
            if (listen(lfd, 4) != 0) {
                (void)fprintf(stderr, "nc: listen failed: %s\n", strerror(errno));
                (void)close(lfd);
                return 1;
            }
            int pr;
            struct pollfd lpfd;
            do {
                lpfd = (struct pollfd){.fd = lfd, .events = POLLIN, .revents = 0};
                pr = poll(&lpfd, 1U, (int)(timeout_s * 1000U));
            } while (pr < 0 && errno == EINTR);
            if (pr <= 0 || (lpfd.revents & POLLIN) == 0) {
                (void)close(lfd);
                return 1;
            }
            int cfd = accept(lfd, NULL, NULL);
            (void)close(lfd);
            if (cfd < 0) {
                return 1;
            }
            int rc = nu_relay_tcp(cfd, timeout_s);
            (void)close(cfd);
            return rc;
        }

        uint8_t *ubuf = (uint8_t *)malloc(2048U);
        if (ubuf == NULL) {
            (void)close(lfd);
            return 1;
        }
        int pr;
        struct pollfd upfd;
        do {
            upfd = (struct pollfd){.fd = lfd, .events = POLLIN, .revents = 0};
            pr = poll(&upfd, 1U, (int)(timeout_s * 1000U));
        } while (pr < 0 && errno == EINTR);
        int rc = 1;
        if (pr > 0 && (upfd.revents & POLLIN) != 0) {
            ssize_t got;
            do {
                got = recv(lfd, ubuf, 2048U, 0);
            } while (got < 0 && errno == EINTR);
            if (got >= 0 && (got == 0 || nu_write_all_fd(STDOUT_FILENO, ubuf, (size_t)got))) {
                rc = 0;
            }
        }
        free(ubuf);
        (void)close(lfd);
        return rc;
    }

    int sock = nu_connect_host_port(family, socktype, host, port, "nc");
    if (sock < 0) {
        return 1;
    }

    if (!opt_udp) {
        int rc = nu_relay_tcp(sock, timeout_s);
        (void)close(sock);
        return rc;
    }

    /* UDP client: read datagram(s) from stdin, send, and collect replies until timeout. */
    uint8_t *ubuf = (uint8_t *)malloc(2048U);
    if (ubuf == NULL) {
        (void)close(sock);
        return 1;
    }
    int rc = 0;
    while (sock != STDIN_FILENO) {
        ssize_t n = read(STDIN_FILENO, ubuf, 1400U);
        if (n < 0) {
            if (errno == EINTR) continue;
            rc = 1;
            break;
        }
        if (n == 0) break;
        if (send(sock, ubuf, (size_t)n, 0) != n) {
            rc = 1;
            break;
        }
        struct pollfd pfd = {.fd = sock, .events = POLLIN, .revents = 0};
        if (poll(&pfd, 1U, (int)(timeout_s * 1000U)) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t got = recv(sock, ubuf, 2048U, 0);
            if (got > 0 && !nu_write_all_fd(STDOUT_FILENO, ubuf, (size_t)got)) {
                rc = 1;
                break;
            }
        }
    }
    free(ubuf);
    (void)close(sock);
    return rc;
}

static const char *find_header_end(const char *buf, size_t len, size_t *delim_len_out)
{
    for (size_t i = 0U; i < len; ++i) {
        if (i + 3U < len && buf[i] == '\r' && buf[i + 1U] == '\n'
            && buf[i + 2U] == '\r' && buf[i + 3U] == '\n') {
            *delim_len_out = 4U;
            return buf + i;
        }
        if (i + 1U < len && buf[i] == '\n' && buf[i + 1U] == '\n') {
            *delim_len_out = 2U;
            return buf + i;
        }
    }
    return NULL;
}

static __attribute__((noinline)) struct tls_conn *httpget_tls_connect(
    int sock,
    const char *host,
    const char *cacert_path,
    bool insecure,
    bool check_time,
    int timeout_ms
)
{
    struct tls_cert_bundle roots = {0};

    if (!insecure) {
        const char *ca = (cacert_path != NULL && cacert_path[0] != '\0')
            ? cacert_path : "/etc/ssl/ca.pem";

        if (!tls_pem_load_certs(ca, TLS_MAX_TRUST_ROOTS, &roots)) {
            (void)fprintf(stderr, "httpget: cannot load CA bundle '%s'\n", ca);
            return NULL;
        }
    }
    struct tls_conn *tc = (struct tls_conn *)calloc(1U, sizeof(*tc));

    if (tc == NULL || !tls_conn_init(tc, sock, false)) {
        tls_cert_bundle_free(&roots);
        free(tc);
        return NULL;
    }
    struct tls_client_cfg cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.hostname = host;
    cfg.alpn = "http/1.1";
    cfg.roots = roots.certs;
    cfg.nroots = roots.count;
    cfg.insecure_skip_verify = insecure;
    cfg.check_time = check_time;
    cfg.now_unix = (int64_t)time(NULL);

    bool ok = tls_handshake_client(tc, &cfg, timeout_ms);

    tls_cert_bundle_free(&roots);
    if (!ok) {
        (void)fprintf(stderr, "httpget: TLS 1.3 handshake failed (alert=%u)\n", (unsigned)tc->last_alert);
        tls_conn_cleanup(tc);
        free(tc);
        return NULL;
    }
    return tc;
}

int nu_cmd_httpget(int argc, char **argv)
{
    int family = AF_UNSPEC;
    bool opt_headers = false;
    bool opt_insecure = false;
    bool opt_check_time = true;
    bool end_opts = false;
    const char *out_path = NULL;
    const char *cacert_path = NULL;
    uint32_t timeout_s = 10U;
    const char *url_str = NULL;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!end_opts && strcmp(a, "--") == 0) {
            end_opts = true;
            continue;
        }
        if (!end_opts && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "-4") == 0) family = AF_INET;
            else if (strcmp(a, "-6") == 0) family = AF_INET6;
            else if (strcmp(a, "-i") == 0) opt_headers = true;
            else if (strcmp(a, "-k") == 0 || strcmp(a, "--insecure") == 0) opt_insecure = true;
            else if (strcmp(a, "--no-time-check") == 0) opt_check_time = false;
            else if (strcmp(a, "--cacert") == 0) {
                if (i + 1 >= argc) {
                    (void)fprintf(stderr, "httpget: --cacert requires path\n");
                    return 1;
                }
                cacert_path = argv[++i];
            } else if (strcmp(a, "-o") == 0) {
                if (i + 1 >= argc) {
                    (void)fprintf(stderr, "httpget: -o requires path\n");
                    return 1;
                }
                out_path = argv[++i];
            } else if (strcmp(a, "-w") == 0) {
                if (i + 1 >= argc || !nu_parse_u32_range(argv[++i], 1U, 300U, &timeout_s)) {
                    (void)fprintf(stderr, "httpget: invalid -w timeout\n");
                    return 1;
                }
            } else {
                (void)fprintf(stderr, "httpget: unknown option '%s'\n", a);
                return 1;
            }
        } else if (url_str == NULL) {
            url_str = a;
        } else {
            (void)fprintf(stderr, "httpget: too many arguments\n");
            return 1;
        }
    }

    if (url_str == NULL) {
        (void)fprintf(
            stderr,
            "usage: httpget [-4|-6] [-i] [-k] [--no-time-check] [--cacert file] [-o file] [-w sec] http[s]://host[:port][/path]\n"
        );
        return 1;
    }

    struct nu_url *u = (struct nu_url *)calloc(1U, sizeof(*u));
    if (u == NULL) {
        (void)fprintf(stderr, "httpget: out of memory\n");
        return 1;
    }
    if (!nu_parse_url(url_str, u)) {
        (void)fprintf(stderr, "httpget: invalid URL '%s'\n", url_str);
        free(u);
        return 1;
    }

    struct sigaction old_pipe, ign_pipe;
    bool pipe_saved = false;

    memset(&ign_pipe, 0, sizeof(ign_pipe));
    ign_pipe.sa_handler = SIG_IGN;
    (void)sigemptyset(&ign_pipe.sa_mask);
    pipe_saved = (sigaction(SIGPIPE, &ign_pipe, &old_pipe) == 0);

    int sock = nu_connect_host_port(family, SOCK_STREAM, u->host, u->port, "httpget");
    if (sock < 0) {
        if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
        free(u);
        return 1;
    }

    struct tls_conn *tls = NULL;
    int timeout_ms = (int)(timeout_s * 1000U);

    if (u->is_https) {
        tls = httpget_tls_connect(sock, u->host, cacert_path, opt_insecure, opt_check_time, timeout_ms);
        if (tls == NULL) {
            if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
            (void)close(sock);
            free(u);
            return 1;
        }
    }

    char *req = (char *)malloc(1024U);
    uint8_t *rx = (uint8_t *)malloc(2048U);
    uint8_t *dec_out = (uint8_t *)malloc(2048U);
    char *hdr_buf = (char *)malloc(4096U);
    if (req == NULL || rx == NULL || dec_out == NULL || hdr_buf == NULL) {
        free(req); free(rx); free(dec_out); free(hdr_buf); free(u);
        if (tls != NULL) { tls_conn_cleanup(tls); free(tls); }
        if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
        (void)close(sock);
        return 1;
    }

    int req_len;
    bool default_port = u->is_https ? (strcmp(u->port, "443") == 0) : (strcmp(u->port, "80") == 0);
    if (u->is_ipv6_lit) {
        req_len = default_port
            ? snprintf(req, 1024U,
                "GET %s HTTP/1.1\r\nHost: [%s]\r\nUser-Agent: micros-httpget/1.0\r\nConnection: close\r\n\r\n",
                u->path, u->host)
            : snprintf(req, 1024U,
                "GET %s HTTP/1.1\r\nHost: [%s]:%s\r\nUser-Agent: micros-httpget/1.0\r\nConnection: close\r\n\r\n",
                u->path, u->host, u->port);
    } else {
        req_len = default_port
            ? snprintf(req, 1024U,
                "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: micros-httpget/1.0\r\nConnection: close\r\n\r\n",
                u->path, u->host)
            : snprintf(req, 1024U,
                "GET %s HTTP/1.1\r\nHost: %s:%s\r\nUser-Agent: micros-httpget/1.0\r\nConnection: close\r\n\r\n",
                u->path, u->host, u->port);
    }
    free(u);

    int rc = 1;
    int out_fd = STDOUT_FILENO;
    bool opened_file = false;
    bool sent_ok = req_len > 0 && (size_t)req_len < 1024U
        && (tls != NULL
            ? tls_write_all(tls, (const uint8_t *)req, (size_t)req_len, timeout_ms)
            : nu_send_all_sock(sock, (const uint8_t *)req, (size_t)req_len));
    if (!sent_ok) {
        (void)fprintf(stderr, "httpget: send failed\n");
        goto cleanup;
    }

    if (out_path != NULL && strcmp(out_path, "-") != 0) {
        out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out_fd < 0) {
            (void)fprintf(stderr, "httpget: cannot open '%s': %s\n", out_path, strerror(errno));
            goto cleanup;
        }
        opened_file = true;
    }

    size_t hdr_len = 0U;
    bool headers_done = false;
    bool no_body = false;
    struct nu_http_resp_meta meta;
    memset(&meta, 0, sizeof(meta));
    struct nu_chunk_dec cdec;
    nu_chunk_dec_init(&cdec);
    uint64_t body_received = 0U;

    for (;;) {
        ssize_t got;

        if (tls != NULL) {
            got = tls_read(tls, rx, 2048U, timeout_ms);
            if (got < 0) {
                goto cleanup;
            }
            if (got == 0) {
                break;
            }
        } else {
            struct pollfd pfd = {.fd = sock, .events = POLLIN, .revents = 0};
            int pr = poll(&pfd, 1U, timeout_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                goto cleanup;
            }
            if (pr == 0) {
                (void)fprintf(stderr, "httpget: timed out\n");
                goto cleanup;
            }
            if ((pfd.revents & POLLNVAL) != 0) {
                goto cleanup;
            }
            got = recv(sock, rx, 2048U, 0);
            if (got < 0) {
                if (errno == EINTR) continue;
                goto cleanup;
            }
            if (got == 0) {
                break;
            }
        }

        const uint8_t *body_ptr = rx;
        size_t body_n = (size_t)got;

        if (!headers_done) {
            size_t avail = 4096U - hdr_len;
            size_t take = body_n < avail ? body_n : avail;
            memcpy(hdr_buf + hdr_len, rx, take);
            hdr_len += take;
            size_t dlen = 0U;
            const char *hend = find_header_end(hdr_buf, hdr_len, &dlen);
            if (hend == NULL) {
                if (hdr_len >= 4096U) {
                    (void)fprintf(stderr, "httpget: response headers too large\n");
                    goto cleanup;
                }
                continue;
            }
            size_t pure_hdr = (size_t)(hend - hdr_buf);
            if (!nu_http_parse_headers(hdr_buf, pure_hdr, &meta)) {
                (void)fprintf(stderr, "httpget: malformed HTTP response\n");
                goto cleanup;
            }
            if (opt_headers) {
                if (!nu_write_all_fd(out_fd, (const uint8_t *)hdr_buf, pure_hdr + dlen)) {
                    goto cleanup;
                }
            }
            headers_done = true;
            if (meta.status_code == 204 || meta.status_code == 304) {
                no_body = true;
                break;
            }
            /* Process leftover bytes that arrived after header delimiter. */
            size_t h_total = pure_hdr + dlen;
            size_t extra_in_hdr = hdr_len - h_total;
            if (extra_in_hdr > 0U) {
                const uint8_t *ep = (const uint8_t *)(hdr_buf + h_total);
                if (meta.is_chunked) {
                    size_t dn = 0U;
                    if (!nu_chunk_dec_feed(&cdec, ep, extra_in_hdr, dec_out, &dn)
                        || (dn > 0U && !nu_write_all_fd(out_fd, dec_out, dn))) {
                        goto cleanup;
                    }
                } else {
                    size_t emit = extra_in_hdr;
                    if (meta.has_content_length && (uint64_t)emit > meta.content_length - body_received) {
                        emit = (size_t)(meta.content_length - body_received);
                    }
                    if (emit > 0U && !nu_write_all_fd(out_fd, ep, emit)) {
                        goto cleanup;
                    }
                    body_received += (uint64_t)emit;
                }
            }
            /* Also process any bytes from rx beyond take (if rx overflowed hdr_buf). */
            body_ptr = rx + take;
            body_n = (size_t)got - take;
        }

        if (body_n > 0U) {
            if (meta.is_chunked) {
                size_t dn = 0U;
                if (!nu_chunk_dec_feed(&cdec, body_ptr, body_n, dec_out, &dn)
                    || (dn > 0U && !nu_write_all_fd(out_fd, dec_out, dn))) {
                    goto cleanup;
                }
            } else {
                size_t emit = body_n;
                if (meta.has_content_length && (uint64_t)emit > meta.content_length - body_received) {
                    emit = (size_t)(meta.content_length - body_received);
                }
                if (emit > 0U && !nu_write_all_fd(out_fd, body_ptr, emit)) {
                    goto cleanup;
                }
                body_received += (uint64_t)emit;
            }
        }

        if (meta.is_chunked && cdec.state == NU_CH_DONE) {
            break;
        }
        if (!meta.is_chunked && meta.has_content_length && body_received >= meta.content_length) {
            break;
        }
    }

    if (!headers_done) {
        (void)fprintf(stderr, "httpget: incomplete HTTP response\n");
        goto cleanup;
    }
    if (!no_body && meta.is_chunked && cdec.state != NU_CH_DONE) {
        (void)fprintf(stderr, "httpget: truncated chunked body\n");
        goto cleanup;
    }
    if (!no_body && !meta.is_chunked && meta.has_content_length && body_received < meta.content_length) {
        (void)fprintf(stderr, "httpget: truncated response body\n");
        goto cleanup;
    }
    rc = (meta.status_code >= 200 && meta.status_code < 300) ? 0 : 1;

cleanup:
    if (tls != NULL) {
        (void)tls_shutdown(tls, 1000);
        tls_conn_cleanup(tls);
        free(tls);
    }
    if (opened_file) {
        (void)close(out_fd);
    }
    free(req);
    free(rx);
    free(dec_out);
    free(hdr_buf);
    (void)close(sock);
    if (pipe_saved) (void)sigaction(SIGPIPE, &old_pipe, NULL);
    return rc;
}
