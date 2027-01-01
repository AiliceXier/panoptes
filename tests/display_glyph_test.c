#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "../main/display_glyph.h"

enum { WIDTH = 17, HEIGHT = 12, GUARD = 2 * WIDTH + 2, FRAME = 2 * WIDTH * HEIGHT };
static const uint8_t letter_a[] = {126, 17, 17, 17, 126};
static const uint8_t space[] = {0, 0, 0, 0, 0};

static bool ink_at(const uint8_t glyph[5], int x, int y)
{
    return x >= 0 && x < 5 && y >= 0 && y < 7 && (glyph[x] & (1u << y));
}

// Check every byte, including the margins, against an independent point
// and eight-neighbour test. Unpainted pixels have unequal RGB565 bytes.
static void check(const uint8_t glyph[5], int x, int y)
{
    uint8_t buf[GUARD + FRAME + GUARD], expected[sizeof(buf)];
    for (size_t i = 0; i < sizeof(buf); i++) buf[i] = (i & 1) ? 0x42 : 0xbd;
    memcpy(expected, buf, sizeof(buf));
    for (int py = 0; py < HEIGHT; py++) {
        for (int px = 0; px < WIDTH; px++) {
            int gx = px - x, gy = py - y;
            bool covered = false;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    covered |= ink_at(glyph, gx + dx, gy + dy);
            if (covered)
                memset(expected + GUARD + (py * WIDTH + px) * 2,
                       ink_at(glyph, gx, gy) ? 0xff : 0, 2);
        }
    }
    display_draw_glyph(buf + GUARD, WIDTH, HEIGHT, x, y, glyph);
    assert(memcmp(buf, expected, sizeof(buf)) == 0);
}

int main(void)
{
    check(space, 2, 2);
    for (int y = -8; y <= HEIGHT + 1; y++)
        for (int x = -6; x <= WIDTH + 1; x++)
            check(letter_a, x, y);

    uint8_t pixels[FRAME], first[FRAME];
    memset(pixels, 0x42, sizeof(pixels));
    display_draw_glyph(pixels, WIDTH, HEIGHT, 2, 2, letter_a);
    memcpy(first, pixels, sizeof(first));
    display_draw_glyph(pixels, WIDTH, HEIGHT, 9, 2, letter_a);
    for (int row = 0; row < HEIGHT; row++)
        assert(memcmp(pixels + row * WIDTH * 2, first + row * WIDTH * 2, 8 * 2) == 0);
    return 0;
}
