#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "micros/fb.h"

static bool io_read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += (size_t)n;
    }
    return true;
}

static bool io_write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);

        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static bool fb_sock_call(const struct fb_sock_req *req, struct fb_sock_resp *resp)
{
    struct sockaddr_un sun;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) {
        return false;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, FB_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return false;
    }
    if (!io_write_full(fd, req, sizeof(*req)) || !io_read_full(fd, resp, sizeof(*resp))) {
        (void)close(fd);
        return false;
    }
    (void)close(fd);
    return resp->magic == FB_PROTO_MAGIC
        && resp->version == FB_PROTO_VERSION
        && resp->op == req->op;
}

static bool parse_u32(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    v = strtoul(s, &end, 0);
    if (end == s || *end != '\0' || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static struct fb_sock_req g_req;
static struct fb_sock_resp g_resp;

int main(int argc, char **argv)
{
    if (argc < 2) {
        (void)fprintf(stderr, "usage: fbctl info | stats | mode W H BPP | fill X Y W H RGB | pixel X Y | text X Y FG BG STR\n");
        return 2;
    }
    if (argc == 2 && strcmp(argv[1], "info") == 0) {
        struct fb_fix_screeninfo fix;
        struct fb_var_screeninfo var;
        int fd = open("/dev/fb0", O_RDONLY);

        if (fd < 0) {
            perror("fbctl: /dev/fb0");
            return 1;
        }
        if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) != 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) != 0) {
            perror("fbctl: ioctl");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("fb0 id=%s mode=%ux%ux%u smem=0x%llx len=%u stride=%u\n",
                     fix.id, (unsigned)var.xres, (unsigned)var.yres, (unsigned)var.bits_per_pixel,
                     (unsigned long long)fix.smem_start, (unsigned)fix.smem_len,
                     (unsigned)fix.line_length);
        return 0;
    }
    if (argc == 5 && strcmp(argv[1], "mode") == 0) {
        struct fb_var_screeninfo var;
        int fd;

        memset(&var, 0, sizeof(var));
        if (!parse_u32(argv[2], &var.xres) || !parse_u32(argv[3], &var.yres)
            || !parse_u32(argv[4], &var.bits_per_pixel)) {
            return 2;
        }
        fd = open("/dev/fb0", O_RDWR);
        if (fd < 0) {
            perror("fbctl: /dev/fb0");
            return 1;
        }
        if (ioctl(fd, FBIOPUT_VSCREENINFO, &var) != 0) {
            perror("fbctl: FBIOPUT_VSCREENINFO");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("fb0 mode=%ux%ux%u\n", (unsigned)var.xres, (unsigned)var.yres,
                     (unsigned)var.bits_per_pixel);
        return 0;
    }

    memset(&g_req, 0, sizeof(g_req));
    g_req.magic = FB_PROTO_MAGIC;
    g_req.version = FB_PROTO_VERSION;

    if (argc == 2 && strcmp(argv[1], "stats") == 0) {
        g_req.op = FB_SOCK_OP_STATS;
        if (!fb_sock_call(&g_req, &g_resp) || g_resp.status != FB_SOCK_OK) {
            return 1;
        }
        (void)printf("fb=%s mode=%ux%ux%u vt=%u reqs=%u dev_ops=%u vt_redraws=%u lu_transfers=%u lu_rollbacks=%u\n",
                     g_resp.fix.id, (unsigned)g_resp.var.xres, (unsigned)g_resp.var.yres,
                     (unsigned)g_resp.var.bits_per_pixel, (unsigned)g_resp.active_vt,
                     (unsigned)g_resp.req_count, (unsigned)g_resp.dev_ops, (unsigned)g_resp.vt_redraws,
                     (unsigned)g_resp.lu_transfers, (unsigned)g_resp.lu_rollbacks);
        return 0;
    }
    if (argc == 7 && strcmp(argv[1], "fill") == 0) {
        g_req.op = FB_SOCK_OP_FILL_RECT;
        if (!parse_u32(argv[2], &g_req.x) || !parse_u32(argv[3], &g_req.y)
            || !parse_u32(argv[4], &g_req.w) || !parse_u32(argv[5], &g_req.h)
            || !parse_u32(argv[6], &g_req.fg)) {
            return 2;
        }
        if (!fb_sock_call(&g_req, &g_resp) || g_resp.status != FB_SOCK_OK) {
            (void)fprintf(stderr, "fbctl: fill failed (%d)\n", (int)g_resp.status);
            return 1;
        }
        return 0;
    }
    if (argc == 4 && strcmp(argv[1], "pixel") == 0) {
        g_req.op = FB_SOCK_OP_READ_PIXEL;
        if (!parse_u32(argv[2], &g_req.x) || !parse_u32(argv[3], &g_req.y)) {
            return 2;
        }
        if (!fb_sock_call(&g_req, &g_resp) || g_resp.status != FB_SOCK_OK) {
            return 1;
        }
        (void)printf("0x%06x\n", (unsigned)g_resp.pixel);
        return 0;
    }
    if (argc == 7 && strcmp(argv[1], "text") == 0) {
        size_t tlen = strlen(argv[6]);

        g_req.op = FB_SOCK_OP_DRAW_TEXT;
        if (!parse_u32(argv[2], &g_req.x) || !parse_u32(argv[3], &g_req.y)
            || !parse_u32(argv[4], &g_req.fg) || !parse_u32(argv[5], &g_req.bg)) {
            return 2;
        }
        if (tlen > sizeof(g_req.text)) {
            tlen = sizeof(g_req.text);
        }
        g_req.text_len = (uint32_t)tlen;
        memcpy(g_req.text, argv[6], tlen);
        if (!fb_sock_call(&g_req, &g_resp) || g_resp.status != FB_SOCK_OK) {
            (void)fprintf(stderr, "fbctl: text failed (%d)\n", (int)g_resp.status);
            return 1;
        }
        return 0;
    }
    (void)fprintf(stderr, "usage: fbctl info | stats | mode W H BPP | fill X Y W H RGB | pixel X Y | text X Y FG BG STR\n");
    return 2;
}
