#include "lib/fb/bochs_fb.h"
#include "lib/fb/font8x16.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "bochs_fb_test FAIL at %s:%d: %s\n",               \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_dispi {
    uint16_t regs[16];
};

static uint16_t mock_rd16(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_dispi *m = (struct mock_dispi *)ctx;
    (void)base;
    if (off >= BOCHS_DISPI_BASE && off < BOCHS_DISPI_BASE + 32U && (off & 1U) == 0U) {
        return m->regs[(off - BOCHS_DISPI_BASE) / 2U];
    }
    return 0U;
}

static void mock_wr16(void *ctx, uintptr_t base, uint32_t off, uint16_t val)
{
    struct mock_dispi *m = (struct mock_dispi *)ctx;
    (void)base;
    if (off >= BOCHS_DISPI_BASE && off < BOCHS_DISPI_BASE + 32U && (off & 1U) == 0U) {
        uint32_t idx = (off - BOCHS_DISPI_BASE) / 2U;
        if (idx != BOCHS_DISPI_ID) {
            m->regs[idx] = val;
        }
    }
}

static void mock_fence(void *ctx) { (void)ctx; }

static bool test_bochs_fb_modes_drawing_and_cells(void)
{
    static uint8_t vram[BOCHS_FB_DEFAULT_VRAM_BYTES];
    struct mock_dispi mock;
    struct bochs_fb_device dev;
    struct bochs_fb_ops ops = {
        .context = &mock,
        .read16 = mock_rd16,
        .write16 = mock_wr16,
        .fence = mock_fence,
    };
    uint8_t raw[16];
    uint8_t raw_back[16];

    memset(&mock, 0, sizeof(mock));
    memset(vram, 0, sizeof(vram));

    /* Reject bad DISPI ID */
    mock.regs[BOCHS_DISPI_ID] = 0x1234U;
    CHECK(!bochs_fb_init(&dev, &ops, (uintptr_t)vram, 0x41000000U, sizeof(vram),
                         0x78000000U, 0x1000U, 640U, 400U, 32U));

    /* Valid DISPI ID 0xb0c5 -> 640x400x32 (250 pages) */
    mock.regs[BOCHS_DISPI_ID] = BOCHS_DISPI_ID5;
    CHECK(bochs_fb_init(&dev, &ops, (uintptr_t)vram, 0x41000000U, sizeof(vram),
                        0x78000000U, 0x1000U, 640U, 400U, 32U));
    CHECK(dev.var.xres == 640U && dev.var.yres == 400U && dev.var.bits_per_pixel == 32U);
    CHECK(dev.fix.smem_len == 640U * 400U * 4U && dev.fix.line_length == 640U * 4U);
    CHECK(strcmp(dev.fix.id, "bochs-display") == 0);

    /* Reject oversized mode exceeding mapped VRAM */
    CHECK(!bochs_fb_set_mode(&dev, &ops, 1024U, 768U, 32U));
    CHECK(!bochs_fb_set_mode(&dev, &ops, 640U, 400U, 24U));

    /* Rectangle fill & clipping + pixel readback */
    bochs_fb_fill_rect(&dev, &ops, 10U, 20U, 30U, 40U, 0x112233U);
    CHECK(bochs_fb_get_pixel(&dev, 10U, 20U) == 0x112233U);
    CHECK(bochs_fb_get_pixel(&dev, 39U, 59U) == 0x112233U);
    CHECK(bochs_fb_get_pixel(&dev, 40U, 60U) == 0x000000U);
    bochs_fb_fill_rect(&dev, &ops, 630U, 390U, 50U, 50U, 0xaabbccU); /* Clipped to edge */
    CHECK(bochs_fb_get_pixel(&dev, 639U, 399U) == 0xaabbccU);

    /* Linear byte write/read (used by /dev/fb0) */
    for (size_t i = 0U; i < sizeof(raw); ++i) {
        raw[i] = (uint8_t)(0x50U + i);
    }
    CHECK(bochs_fb_write_bytes(&dev, &ops, 128U, raw, sizeof(raw)) == sizeof(raw));
    memset(raw_back, 0, sizeof(raw_back));
    CHECK(bochs_fb_read_bytes(&dev, &ops, 128U, raw_back, sizeof(raw_back)) == sizeof(raw));
    CHECK(memcmp(raw, raw_back, sizeof(raw)) == 0);
    CHECK(bochs_fb_write_bytes(&dev, &ops, dev.fix.smem_len, raw, 4U) == 0U);

    /* Font 8x16 text rendering & cell grid rendering */
    bochs_fb_draw_text(&dev, &ops, 0U, 0U, "HI", 2U, 0xffffffU, 0x000080U);
    {
        uint32_t fg_count = 0U;
        uint32_t bg_count = 0U;

        for (uint32_t y = 0U; y < FB_FONT_HEIGHT; ++y) {
            for (uint32_t x = 0U; x < FB_FONT_WIDTH; ++x) {
                uint32_t p = bochs_fb_get_pixel(&dev, x, y);
                if (p == 0xffffffU) ++fg_count;
                if (p == 0x000080U) ++bg_count;
            }
        }
        CHECK(fg_count > 10U && bg_count > 10U && fg_count + bg_count == FB_FONT_WIDTH * FB_FONT_HEIGHT);
    }

    /* Render 2x1 cells with cursor inversion on cell (1, 0) */
    {
        struct bochs_fb_cell cells[2] = {
            { .ch = 'A', .fg = 15U, .bg = 0U },
            { .ch = ' ', .fg = 15U, .bg = 0U },
        };
        bochs_fb_render_cells(&dev, &ops, cells, 2U, 1U, 1U, 0U);
        /* Cursor cell (1,0) space with inverted fg=15/bg=0 must render white (0xffffff) */
        CHECK(bochs_fb_get_pixel(&dev, FB_FONT_WIDTH + 2U, 2U) == 0xffffffU);
    }

    /* Switch to 16bpp RGB565 (640x480x16 = 600 KiB <= 1000 KiB) */
    CHECK(bochs_fb_set_mode(&dev, &ops, 640U, 480U, 16U));
    CHECK(dev.var.bits_per_pixel == 16U && dev.fix.smem_len == 640U * 480U * 2U);
    bochs_fb_put_pixel(&dev, 5U, 5U, 0xff0000U);
    CHECK((bochs_fb_get_pixel(&dev, 5U, 5U) >> 16) == 0xffU);

    /* Regression: warm-init rejects unsupported/oversized modes even if hardware regs match! */
    mock.regs[BOCHS_DISPI_ENABLE] = BOCHS_DISPI_ENABLED | BOCHS_DISPI_LFB_ENABLED;
    mock.regs[BOCHS_DISPI_XRES] = 1024U;
    mock.regs[BOCHS_DISPI_YRES] = 768U;
    mock.regs[BOCHS_DISPI_BPP] = 32U;
    mock.regs[BOCHS_DISPI_VIRT_WIDTH] = 1024U;
    CHECK(!bochs_fb_init(&dev, &ops, (uintptr_t)vram, 0x41000000U, sizeof(vram),
                         0x78000000U, 0x1000U, 1024U, 768U, 32U));
    /* Regression: warm-init with mismatched VIRT_WIDTH reprograms clean mode! */
    mock.regs[BOCHS_DISPI_XRES] = 640U;
    mock.regs[BOCHS_DISPI_YRES] = 400U;
    mock.regs[BOCHS_DISPI_BPP] = 32U;
    mock.regs[BOCHS_DISPI_VIRT_WIDTH] = 800U;
    CHECK(bochs_fb_init(&dev, &ops, (uintptr_t)vram, 0x41000000U, sizeof(vram),
                        0x78000000U, 0x1000U, 640U, 400U, 32U));
    CHECK(mock.regs[BOCHS_DISPI_VIRT_WIDTH] == 640U);
    /* Warm-init with exact matching state preserves VRAM without toggling ENABLE */
    bochs_fb_put_pixel(&dev, 12U, 12U, 0x55aa33U);
    CHECK(bochs_fb_init(&dev, &ops, (uintptr_t)vram, 0x41000000U, sizeof(vram),
                        0x78000000U, 0x1000U, 640U, 400U, 32U));
    CHECK(bochs_fb_get_pixel(&dev, 12U, 12U) == 0x55aa33U);
    return true;
}

int main(void)
{
    if (!test_bochs_fb_modes_drawing_and_cells()) {
        return 1;
    }
    printf("bochs_fb_test: PASS\n");
    return 0;
}
