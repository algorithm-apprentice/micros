#ifndef FB_BOCHS_FB_H
#define FB_BOCHS_FB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/fb.h"

/*
 * Pure user-space Bochs VBE DISPI (QEMU bochs-display, PCI 1234:1111)
 * framebuffer driver (ADR-0272). Freestanding C17, zero implicit libcalls.
 */
enum {
    BOCHS_FB_VENDOR_ID = 0x1234U,
    BOCHS_FB_DEVICE_ID = 0x1111U,

    /* BAR2 MMIO register offsets */
    BOCHS_DISPI_BASE = 0x500U,
    BOCHS_DISPI_ID = 0x00U,
    BOCHS_DISPI_XRES = 0x01U,
    BOCHS_DISPI_YRES = 0x02U,
    BOCHS_DISPI_BPP = 0x03U,
    BOCHS_DISPI_ENABLE = 0x04U,
    BOCHS_DISPI_BANK = 0x05U,
    BOCHS_DISPI_VIRT_WIDTH = 0x06U,
    BOCHS_DISPI_VIRT_HEIGHT = 0x07U,
    BOCHS_DISPI_X_OFFSET = 0x08U,
    BOCHS_DISPI_Y_OFFSET = 0x09U,

    BOCHS_DISPI_ID0 = 0xb0c0U,
    BOCHS_DISPI_ID5 = 0xb0c5U,

    BOCHS_DISPI_DISABLED = 0x0000U,
    BOCHS_DISPI_ENABLED = 0x0001U,
    BOCHS_DISPI_LFB_ENABLED = 0x0040U,

    /* Default mode: 640x400x32 (250 pages VRAM + 1 page BAR2 <= 256 pages, exact 80x25 @ 8x16) */
    BOCHS_FB_DEFAULT_XRES = 640U,
    BOCHS_FB_DEFAULT_YRES = 400U,
    BOCHS_FB_DEFAULT_BPP = 32U,
    BOCHS_FB_DEFAULT_VRAM_BYTES = 250U * 4096U,
};

struct bochs_fb_ops {
    void *context;
    uint16_t (*read16)(void *context, uintptr_t base, uint32_t offset);
    void (*write16)(void *context, uintptr_t base, uint32_t offset, uint16_t value);
    void (*fence)(void *context);
};

struct bochs_fb_cell {
    uint8_t ch;
    uint8_t fg; /* ANSI color 0..15 */
    uint8_t bg; /* ANSI color 0..15 */
    uint8_t flags;
};

struct bochs_fb_device {
    uintptr_t vram_va;
    uint64_t vram_pa;
    uint32_t vram_len;
    uintptr_t reg_va;
    uint32_t reg_len;
    uint16_t dispi_id;
    bool initialized;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
};

bool bochs_fb_init(
    struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uintptr_t vram_va,
    uint64_t vram_pa,
    uint32_t vram_len,
    uintptr_t reg_va,
    uint32_t reg_len,
    uint32_t xres,
    uint32_t yres,
    uint32_t bpp
);

bool bochs_fb_set_mode(
    struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t xres,
    uint32_t yres,
    uint32_t bpp
);

void bochs_fb_put_pixel(
    const struct bochs_fb_device *dev,
    uint32_t x,
    uint32_t y,
    uint32_t rgb888
);

uint32_t bochs_fb_get_pixel(
    const struct bochs_fb_device *dev,
    uint32_t x,
    uint32_t y
);

void bochs_fb_fill_rect(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t x,
    uint32_t y,
    uint32_t w,
    uint32_t h,
    uint32_t rgb888
);

size_t bochs_fb_write_bytes(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t offset,
    const uint8_t *src,
    size_t len
);

size_t bochs_fb_read_bytes(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t offset,
    uint8_t *dst,
    size_t len
);

void bochs_fb_draw_char(
    const struct bochs_fb_device *dev,
    uint32_t px,
    uint32_t py,
    uint8_t ch,
    uint32_t fg_rgb,
    uint32_t bg_rgb
);

void bochs_fb_draw_text(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t px,
    uint32_t py,
    const char *text,
    size_t len,
    uint32_t fg_rgb,
    uint32_t bg_rgb
);

uint32_t bochs_fb_ansi_color(uint8_t idx);

void bochs_fb_render_cells(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    const struct bochs_fb_cell *cells,
    uint32_t cols,
    uint32_t rows,
    uint32_t cursor_col,
    uint32_t cursor_row
);

#endif
