#include "lib/fb/bochs_fb.h"

#include "lib/fb/font8x16.h"

static void fb_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static bool fb_ops_valid(const struct bochs_fb_ops *ops)
{
    return ops != NULL && ops->read16 != NULL && ops->write16 != NULL && ops->fence != NULL;
}

static uint16_t dispi_rd(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t reg_idx
)
{
    return ops->read16(ops->context, dev->reg_va, BOCHS_DISPI_BASE + reg_idx * 2U);
}

static void dispi_wr(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t reg_idx,
    uint16_t val
)
{
    ops->write16(ops->context, dev->reg_va, BOCHS_DISPI_BASE + reg_idx * 2U, val);
    ops->fence(ops->context);
}

static uint16_t rgb888_to_rgb565(uint32_t rgb)
{
    uint16_t r = (uint16_t)((rgb >> 19) & 0x1fU);
    uint16_t g = (uint16_t)((rgb >> 10) & 0x3fU);
    uint16_t b = (uint16_t)((rgb >> 3) & 0x1fU);

    return (uint16_t)((r << 11) | (g << 5) | b);
}

static uint32_t rgb565_to_rgb888(uint16_t c)
{
    uint32_t r = (((uint32_t)(c >> 11) & 0x1fU) * 255U) / 31U;
    uint32_t g = (((uint32_t)(c >> 5) & 0x3fU) * 255U) / 63U;
    uint32_t b = (((uint32_t)c & 0x1fU) * 255U) / 31U;

    return (r << 16) | (g << 8) | b;
}

static bool mode_supported(uint32_t xres, uint32_t yres, uint32_t bpp, uint32_t vram_len)
{
    uint64_t bytes_per_pixel;
    uint64_t fb_bytes;

    if (bpp != 16U && bpp != 32U) {
        return false;
    }
    if (xres < 64U || xres > 1280U || (xres & 7U) != 0U || yres < 64U || yres > 1024U) {
        return false;
    }
    bytes_per_pixel = bpp / 8U;
    fb_bytes = (uint64_t)xres * (uint64_t)yres * bytes_per_pixel;
    return fb_bytes > 0U && fb_bytes <= (uint64_t)vram_len;
}

static void populate_screeninfo(struct bochs_fb_device *dev, uint32_t xres, uint32_t yres, uint32_t bpp)
{
    static const char k_id[] = "bochs-display";
    uint32_t bytes_pp = bpp / 8U;

    fb_zero(&dev->fix, sizeof(dev->fix));
    for (size_t i = 0U; i < sizeof(k_id) && i < sizeof(dev->fix.id); ++i) {
        dev->fix.id[i] = k_id[i];
    }
    dev->fix.smem_start = dev->vram_pa;
    dev->fix.smem_len = xres * yres * bytes_pp;
    dev->fix.type = FB_TYPE_PACKED_PIXELS;
    dev->fix.visual = FB_VISUAL_TRUECOLOR;
    dev->fix.line_length = xres * bytes_pp;

    fb_zero(&dev->var, sizeof(dev->var));
    dev->var.xres = xres;
    dev->var.yres = yres;
    dev->var.xres_virtual = xres;
    dev->var.yres_virtual = yres;
    dev->var.bits_per_pixel = bpp;
    if (bpp == 32U) {
        dev->var.red = (struct fb_bitfield){ .offset = 16U, .length = 8U, .msb_right = 0U };
        dev->var.green = (struct fb_bitfield){ .offset = 8U, .length = 8U, .msb_right = 0U };
        dev->var.blue = (struct fb_bitfield){ .offset = 0U, .length = 8U, .msb_right = 0U };
        dev->var.transp = (struct fb_bitfield){ .offset = 24U, .length = 8U, .msb_right = 0U };
    } else {
        dev->var.red = (struct fb_bitfield){ .offset = 11U, .length = 5U, .msb_right = 0U };
        dev->var.green = (struct fb_bitfield){ .offset = 5U, .length = 6U, .msb_right = 0U };
        dev->var.blue = (struct fb_bitfield){ .offset = 0U, .length = 5U, .msb_right = 0U };
    }
}

bool bochs_fb_set_mode(
    struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t xres,
    uint32_t yres,
    uint32_t bpp
)
{
    uint16_t rx;
    uint16_t ry;
    uint16_t rb;
    uint16_t ren;

    if (dev == NULL || !fb_ops_valid(ops) || dev->reg_va == 0U || dev->vram_va == 0U) {
        return false;
    }
    if (!mode_supported(xres, yres, bpp, dev->vram_len)) {
        return false;
    }
    dispi_wr(dev, ops, BOCHS_DISPI_ENABLE, BOCHS_DISPI_DISABLED);
    dispi_wr(dev, ops, BOCHS_DISPI_XRES, (uint16_t)xres);
    dispi_wr(dev, ops, BOCHS_DISPI_YRES, (uint16_t)yres);
    dispi_wr(dev, ops, BOCHS_DISPI_BPP, (uint16_t)bpp);
    dispi_wr(dev, ops, BOCHS_DISPI_VIRT_WIDTH, (uint16_t)xres);
    dispi_wr(dev, ops, BOCHS_DISPI_VIRT_HEIGHT, (uint16_t)yres);
    dispi_wr(dev, ops, BOCHS_DISPI_X_OFFSET, 0U);
    dispi_wr(dev, ops, BOCHS_DISPI_Y_OFFSET, 0U);
    dispi_wr(dev, ops, BOCHS_DISPI_BANK, 0U);
    dispi_wr(dev, ops, BOCHS_DISPI_ENABLE, BOCHS_DISPI_ENABLED | BOCHS_DISPI_LFB_ENABLED);

    rx = dispi_rd(dev, ops, BOCHS_DISPI_XRES);
    ry = dispi_rd(dev, ops, BOCHS_DISPI_YRES);
    rb = dispi_rd(dev, ops, BOCHS_DISPI_BPP);
    ren = dispi_rd(dev, ops, BOCHS_DISPI_ENABLE);
    if (rx != (uint16_t)xres || ry != (uint16_t)yres || rb != (uint16_t)bpp
        || (ren & BOCHS_DISPI_ENABLED) == 0U) {
        return false;
    }
    populate_screeninfo(dev, xres, yres, bpp);
    return true;
}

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
)
{
    uint16_t id;

    if (
        dev == NULL
        || !fb_ops_valid(ops)
        || vram_va == 0U
        || vram_len < 4096U
        || reg_va == 0U
        || reg_len < 0x600U
    ) {
        return false;
    }
    fb_zero(dev, sizeof(*dev));
    dev->vram_va = vram_va;
    dev->vram_pa = vram_pa;
    dev->vram_len = vram_len;
    dev->reg_va = reg_va;
    dev->reg_len = reg_len;

    id = dispi_rd(dev, ops, BOCHS_DISPI_ID);
    if (id < BOCHS_DISPI_ID0 || id > BOCHS_DISPI_ID5) {
        return false;
    }
    if (!mode_supported(xres, yres, bpp, vram_len)) {
        return false;
    }
    dev->dispi_id = id;
    if (
        (dispi_rd(dev, ops, BOCHS_DISPI_ENABLE) & (BOCHS_DISPI_ENABLED | BOCHS_DISPI_LFB_ENABLED))
            == (BOCHS_DISPI_ENABLED | BOCHS_DISPI_LFB_ENABLED)
        && dispi_rd(dev, ops, BOCHS_DISPI_XRES) == (uint16_t)xres
        && dispi_rd(dev, ops, BOCHS_DISPI_YRES) == (uint16_t)yres
        && dispi_rd(dev, ops, BOCHS_DISPI_BPP) == (uint16_t)bpp
        && dispi_rd(dev, ops, BOCHS_DISPI_VIRT_WIDTH) == (uint16_t)xres
        && dispi_rd(dev, ops, BOCHS_DISPI_X_OFFSET) == 0U
        && dispi_rd(dev, ops, BOCHS_DISPI_Y_OFFSET) == 0U
        && dispi_rd(dev, ops, BOCHS_DISPI_BANK) == 0U
    ) {
        populate_screeninfo(dev, xres, yres, bpp);
        dev->initialized = true;
        return true;
    }
    if (!bochs_fb_set_mode(dev, ops, xres, yres, bpp)) {
        return false;
    }
    dev->initialized = true;
    return true;
}

void bochs_fb_put_pixel(
    const struct bochs_fb_device *dev,
    uint32_t x,
    uint32_t y,
    uint32_t rgb888
)
{
    uint32_t off;

    if (dev == NULL || !dev->initialized || x >= dev->var.xres || y >= dev->var.yres) {
        return;
    }
    if (dev->var.bits_per_pixel == 32U) {
        off = y * dev->fix.line_length + x * 4U;
        *(volatile uint32_t *)(dev->vram_va + (uintptr_t)off) = rgb888 & UINT32_C(0x00ffffff);
    } else {
        off = y * dev->fix.line_length + x * 2U;
        *(volatile uint16_t *)(dev->vram_va + (uintptr_t)off) = rgb888_to_rgb565(rgb888);
    }
}

uint32_t bochs_fb_get_pixel(
    const struct bochs_fb_device *dev,
    uint32_t x,
    uint32_t y
)
{
    uint32_t off;

    if (dev == NULL || !dev->initialized || x >= dev->var.xres || y >= dev->var.yres) {
        return 0U;
    }
    if (dev->var.bits_per_pixel == 32U) {
        off = y * dev->fix.line_length + x * 4U;
        return *(const volatile uint32_t *)(dev->vram_va + (uintptr_t)off) & UINT32_C(0x00ffffff);
    }
    off = y * dev->fix.line_length + x * 2U;
    return rgb565_to_rgb888(*(const volatile uint16_t *)(dev->vram_va + (uintptr_t)off));
}

void bochs_fb_fill_rect(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t x,
    uint32_t y,
    uint32_t w,
    uint32_t h,
    uint32_t rgb888
)
{
    uint32_t x_end;
    uint32_t y_end;

    if (dev == NULL || !dev->initialized || x >= dev->var.xres || y >= dev->var.yres) {
        return;
    }
    x_end = w > dev->var.xres - x ? dev->var.xres : x + w;
    y_end = h > dev->var.yres - y ? dev->var.yres : y + h;
    for (uint32_t py = y; py < y_end; ++py) {
        for (uint32_t px = x; px < x_end; ++px) {
            bochs_fb_put_pixel(dev, px, py, rgb888);
        }
    }
    if (ops != NULL && ops->fence != NULL) {
        ops->fence(ops->context);
    }
}

size_t bochs_fb_write_bytes(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t offset,
    const uint8_t *src,
    size_t len
)
{
    size_t avail;
    size_t n;
    volatile uint8_t *dst;

    if (dev == NULL || !dev->initialized || src == NULL || offset >= dev->fix.smem_len) {
        return 0U;
    }
    avail = (size_t)(dev->fix.smem_len - offset);
    n = len < avail ? len : avail;
    dst = (volatile uint8_t *)(dev->vram_va + (uintptr_t)offset);
    for (size_t i = 0U; i < n; ++i) {
        dst[i] = src[i];
    }
    if (ops != NULL && ops->fence != NULL) {
        ops->fence(ops->context);
    }
    return n;
}

size_t bochs_fb_read_bytes(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t offset,
    uint8_t *dst,
    size_t len
)
{
    size_t avail;
    size_t n;
    const volatile uint8_t *src;

    if (dev == NULL || !dev->initialized || dst == NULL || offset >= dev->fix.smem_len) {
        return 0U;
    }
    if (ops != NULL && ops->fence != NULL) {
        ops->fence(ops->context);
    }
    avail = (size_t)(dev->fix.smem_len - offset);
    n = len < avail ? len : avail;
    src = (const volatile uint8_t *)(dev->vram_va + (uintptr_t)offset);
    for (size_t i = 0U; i < n; ++i) {
        dst[i] = src[i];
    }
    return n;
}

void bochs_fb_draw_char(
    const struct bochs_fb_device *dev,
    uint32_t px,
    uint32_t py,
    uint8_t ch,
    uint32_t fg_rgb,
    uint32_t bg_rgb
)
{
    if (dev == NULL || !dev->initialized) {
        return;
    }
    for (uint32_t row = 0U; row < FB_FONT_HEIGHT; ++row) {
        uint8_t bits = fb_font8x16_row(ch, row);
        uint32_t yy = py + row;

        if (yy >= dev->var.yres) {
            break;
        }
        for (uint32_t col = 0U; col < FB_FONT_WIDTH; ++col) {
            uint32_t xx = px + col;

            if (xx >= dev->var.xres) {
                break;
            }
            bochs_fb_put_pixel(dev, xx, yy, ((bits & (0x80U >> col)) != 0U) ? fg_rgb : bg_rgb);
        }
    }
}

void bochs_fb_draw_text(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    uint32_t px,
    uint32_t py,
    const char *text,
    size_t len,
    uint32_t fg_rgb,
    uint32_t bg_rgb
)
{
    if (dev == NULL || !dev->initialized || text == NULL) {
        return;
    }
    for (size_t i = 0U; i < len; ++i) {
        uint32_t x = px + (uint32_t)i * FB_FONT_WIDTH;

        if (x >= dev->var.xres) {
            break;
        }
        bochs_fb_draw_char(dev, x, py, (uint8_t)text[i], fg_rgb, bg_rgb);
    }
    if (ops != NULL && ops->fence != NULL) {
        ops->fence(ops->context);
    }
}

uint32_t bochs_fb_ansi_color(uint8_t idx)
{
    static const uint32_t k_palette[16] = {
        0x000000U, 0xaa0000U, 0x00aa00U, 0xaa5500U,
        0x0000aaU, 0xaa00aaU, 0x00aaaaU, 0xccccccU,
        0x555555U, 0xff5555U, 0x55ff55U, 0xffff55U,
        0x5555ffU, 0xff55ffU, 0x55ffffU, 0xffffffU,
    };

    return k_palette[idx & 0x0fU];
}

void bochs_fb_render_cells(
    const struct bochs_fb_device *dev,
    const struct bochs_fb_ops *ops,
    const struct bochs_fb_cell *cells,
    uint32_t cols,
    uint32_t rows,
    uint32_t cursor_col,
    uint32_t cursor_row
)
{
    if (dev == NULL || !dev->initialized || cells == NULL) {
        return;
    }
    for (uint32_t r = 0U; r < rows; ++r) {
        uint32_t py = r * FB_FONT_HEIGHT;

        if (py >= dev->var.yres) {
            break;
        }
        for (uint32_t c = 0U; c < cols; ++c) {
            const struct bochs_fb_cell *cell = &cells[r * cols + c];
            uint32_t fg = bochs_fb_ansi_color(cell->fg);
            uint32_t bg = bochs_fb_ansi_color(cell->bg);
            uint32_t px = c * FB_FONT_WIDTH;

            if (px >= dev->var.xres) {
                break;
            }
            if (r == cursor_row && c == cursor_col) {
                uint32_t tmp = fg;
                fg = bg;
                bg = tmp;
            }
            bochs_fb_draw_char(dev, px, py, cell->ch ? cell->ch : (uint8_t)' ', fg, bg);
        }
    }
    if (ops != NULL && ops->fence != NULL) {
        ops->fence(ops->context);
    }
}
