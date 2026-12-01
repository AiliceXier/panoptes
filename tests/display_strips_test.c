#include <assert.h>
#include <stdbool.h>
#include "../main/display_strips.h"

enum { HEIGHT = 240 };
static uint8_t source[HEIGHT * LCD_ROW_BYTES], output[sizeof(source)];
static uint8_t dma[2][STRIP_BYTES];
static int rows, completed_rows, pending_rows;
static bool dual;
static const uint8_t *pending;

static void submit(int y, int count, const uint8_t *data)
{
    assert(pending == NULL && y == completed_rows);
    assert(count > 0 && count <= STRIP_ROWS && y + count <= rows);
    assert(data == dma[0] || (dual && data == dma[1]));
    pending = data;
    pending_rows = count;
}

static void complete(void)
{
    assert(pending != NULL);
    int next_y = completed_rows + pending_rows;
    if (dual && next_y < rows) {
        int count = rows - next_y < STRIP_ROWS ? rows - next_y : STRIP_ROWS;
        const uint8_t *other = pending == dma[0] ? dma[1] : dma[0];
        // The next strip must already be staged while the current DMA still owns pending.
        assert(memcmp(other, source + next_y * LCD_ROW_BYTES, count * LCD_ROW_BYTES) == 0);
    }
    memcpy(output + completed_rows * LCD_ROW_BYTES, pending, pending_rows * LCD_ROW_BYTES);
    completed_rows = next_y;
    pending = NULL;
}

static void run(int paint_rows, bool use_two)
{
    rows = paint_rows;
    dual = use_two;
    completed_rows = 0;
    memset(dma, 0, sizeof(dma));
    memset(output, 0, sizeof(output));
    uint8_t *strips[] = {dma[0], dual ? dma[1] : NULL};
    display_flush_strips(source, rows, strips, submit, complete);
    assert(pending == NULL && completed_rows == rows);
    assert(memcmp(output, source, rows * LCD_ROW_BYTES) == 0);
    if (rows < HEIGHT) assert(output[rows * LCD_ROW_BYTES] == 0);
}

int main(void)
{
    for (int y = 0; y < HEIGHT; y++) memset(source + y * LCD_ROW_BYTES, y + 1, LCD_ROW_BYTES);
    for (int n = 1; n <= 2; n++) {
        run(HEIGHT, n == 2);   // Full LIVE frame or first WAIT
        run(24, n == 2);       // WAIT status, including an eight-row tail
        run(1, n == 2);
    }
    return 0;
}
