#pragma once

#include <stdint.h>
#include <string.h>

enum {
    LCD_WIDTH = 320,
    LCD_ROW_BYTES = LCD_WIDTH * sizeof(uint16_t),
    STRIP_ROWS = 16,
    STRIP_BYTES = STRIP_ROWS * LCD_ROW_BYTES,
};

// The panel reads each submitted buffer until wait_done returns. With two
// buffers the next PSRAM copy can run while the previous strip is on the bus.
static inline void display_flush_strips(const uint8_t *pixels, int rows, uint8_t *const strips[2],
                                       void (*submit)(int, int, const uint8_t *),
                                       void (*wait_done)(void))
{
    unsigned slot = 0;
    for (int y = 0; y < rows; y += STRIP_ROWS) {
        int count = rows - y < STRIP_ROWS ? rows - y : STRIP_ROWS;
        memcpy(strips[slot], pixels + y * LCD_ROW_BYTES, count * LCD_ROW_BYTES);
        if (strips[1] && y > 0) wait_done();
        submit(y, count, strips[slot]);
        if (strips[1] && y + count < rows) slot = 1 - slot;
        else wait_done();
    }
}
