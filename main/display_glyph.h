#pragma once

#include <stddef.h>
#include <stdint.h>

// 5x7 ink at (x,y), padded with one pixel on all sides. The two spare
// columns in the seven-pixel text advance keep adjacent outlines disjoint.
static inline void display_draw_glyph(uint8_t *pixels, int width, int height,
                                      int x, int y, const uint8_t glyph[5])
{
    if (x < -5 || x > width || y < -7 || y > height) return;
    unsigned ink[7] = {0};
    for (int col = 0; col < 5; col++) ink[col + 1] = (glyph[col] & 0x7fu) << 1;

    for (int col = 0; col < 7; col++) {
        int px = x + col - 1;
        if (px < 0 || px >= width) continue;
        unsigned adjacent = ink[col];
        if (col > 0) adjacent |= ink[col - 1];
        if (col < 6) adjacent |= ink[col + 1];
        if (!adjacent) continue;
        unsigned covered = adjacent | (adjacent >> 1) | (adjacent << 1);
        for (int row = 0; row < 9; row++) {
            int py = y + row - 1;
            unsigned bit = 1u << row;
            if (py < 0 || py >= height || !(covered & bit)) continue;
            uint8_t *dst = pixels + ((size_t)py * width + px) * 2;
            // Black and white are byte-order independent in RGB565.
            dst[0] = dst[1] = (ink[col] & bit) ? 0xff : 0;
        }
    }
}
