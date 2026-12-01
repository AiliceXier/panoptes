#include <assert.h>
#include "../main/display_window.h"

int main(void)
{
    const int64_t second = 1000000;
    display_window_t window = display_window_begin(0);
    display_window_add_frame(&window, second, 2200);
    display_window_add_frame(&window, 3 * second, 4100);
    assert(window.frames == 2 && window.jpeg_bytes == 6300);
    assert(display_window_max_gap(&window, 4 * second) == 2 * second);
    assert(display_window_max_gap(&window, 60 * second) == 57 * second);

    window = display_window_begin(60 * second);
    assert(window.frames == 0 && window.jpeg_bytes == 0);
    assert(display_window_max_gap(&window, 120 * second) == 60 * second);
    window = display_window_begin(120 * second);
    display_window_add_frame(&window, 124 * second, 1400);
    assert(display_window_max_gap(&window, 126 * second) == 4 * second);
    assert(window.frames == 1 && window.jpeg_bytes == 1400);
    return 0;
}
