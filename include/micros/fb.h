#ifndef MICROS_FB_H
#define MICROS_FB_H

#include <stdint.h>

/*
 * Framebuffer (/dev/fb0, /proc/fb_driver, /var/run/fb.sock) ABI (ADR-0272).
 */
#define FB_SOCKET_PATH "/var/run/fb.sock"
#define FB_DRIVER_PROC_PATH "/proc/fb_driver"
#define FB_PROTO_MAGIC UINT32_C(0x46425356)
#define FB_PROTO_VERSION UINT32_C(1)
#define FB_LU_MAGIC UINT32_C(0x46424c55)
#define FB_LU_VERSION UINT32_C(1)

/* Linux-compatible framebuffer ioctl numbers */
#define FBIOGET_VSCREENINFO 0x4600UL
#define FBIOPUT_VSCREENINFO 0x4601UL
#define FBIOGET_FSCREENINFO 0x4602UL

enum {
    FB_DRIVER_CHUNK_MAX = 1024,
    FB_TYPE_PACKED_PIXELS = 0,
    FB_VISUAL_TRUECOLOR = 2,
};

#ifndef _MICROS_FB_SCREENINFO_DEFINED
#define _MICROS_FB_SCREENINFO_DEFINED
struct fb_bitfield {
    uint32_t offset;
    uint32_t length;
    uint32_t msb_right;
};

struct fb_fix_screeninfo {
    char id[16];
    uint64_t smem_start;
    uint32_t smem_len;
    uint32_t type;
    uint32_t visual;
    uint32_t line_length;
    uint32_t reserved[2];
};

struct fb_var_screeninfo {
    uint32_t xres;
    uint32_t yres;
    uint32_t xres_virtual;
    uint32_t yres_virtual;
    uint32_t xoffset;
    uint32_t yoffset;
    uint32_t bits_per_pixel;
    uint32_t grayscale;
    struct fb_bitfield red;
    struct fb_bitfield green;
    struct fb_bitfield blue;
    struct fb_bitfield transp;
};
#endif

/*
 * Acyclic VFS <-> /sbin/fbd bridge wire packets carried over /proc/fb_driver:
 *  - Driver writes FB_DRV_MSG_REGISTER with current fix/var info on attach.
 *  - Driver reads struct fb_driver_req (blocking/pollable) for /dev/fb0 I/O.
 *  - Driver writes struct fb_driver_resp with matching req_id and updated info.
 */
enum fb_driver_op {
    FB_DRV_OP_REGISTER = 1,
    FB_DRV_OP_READ = 2,
    FB_DRV_OP_WRITE = 3,
    FB_DRV_OP_SET_VAR = 4,
};

struct fb_driver_req {
    uint32_t req_id;
    uint32_t op;
    uint32_t offset;
    uint32_t length;
    struct fb_var_screeninfo var;
    uint8_t data[FB_DRIVER_CHUNK_MAX];
};

struct fb_driver_resp {
    uint32_t req_id;
    uint32_t op;
    int32_t status; /* 0 or negative errno-like code */
    uint32_t length;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    uint8_t data[FB_DRIVER_CHUNK_MAX];
};

/* Control socket (/var/run/fb.sock) wire protocol for /sbin/fbctl */
enum fb_sock_op {
    FB_SOCK_OP_INFO = 1,
    FB_SOCK_OP_SET_MODE = 2,
    FB_SOCK_OP_FILL_RECT = 3,
    FB_SOCK_OP_DRAW_TEXT = 4,
    FB_SOCK_OP_READ_PIXEL = 5,
    FB_SOCK_OP_STATS = 6,
};

enum fb_sock_status {
    FB_SOCK_OK = 0,
    FB_SOCK_ERR_PERM = -1,
    FB_SOCK_ERR_INVAL = -22,
    FB_SOCK_ERR_IO = -5,
};

struct fb_sock_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t fg;
    uint32_t bg;
    uint32_t bpp;
    uint32_t text_len;
    char text[64];
};

struct fb_sock_resp {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t pixel;
    uint32_t active_vt;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    uint32_t req_count;
    uint32_t dev_ops;
    uint32_t vt_redraws;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t reserved;
};

struct fb_lu_state {
    uint32_t magic;
    uint32_t version;
    uint32_t xres;
    uint32_t yres;
    uint32_t bpp;
    uint32_t req_count;
    uint32_t dev_ops;
    uint32_t vt_redraws;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

_Static_assert(sizeof(struct fb_fix_screeninfo) == 48U, "fb_fix_screeninfo ABI");
_Static_assert(sizeof(struct fb_var_screeninfo) == 80U, "fb_var_screeninfo ABI");
_Static_assert(sizeof(struct fb_sock_req) == 112U, "fb_sock_req ABI");
_Static_assert(sizeof(struct fb_lu_state) <= 4096U, "fb_lu_state fits SEF grant");

#endif
