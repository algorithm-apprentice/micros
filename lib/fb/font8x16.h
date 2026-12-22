#ifndef FB_FONT8X16_H
#define FB_FONT8X16_H

#include <stdint.h>

enum {
    FB_FONT_WIDTH = 8,
    FB_FONT_HEIGHT = 16,
};

/* Return 8-pixel row bitmap (MSB = leftmost pixel) for ASCII ch at row 0..15. */
uint8_t fb_font8x16_row(uint8_t ch, uint32_t row);

#endif
