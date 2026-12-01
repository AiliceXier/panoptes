#include <assert.h>
#include "../main/display_window.h"

int main(void)
{
    const int64_t second = 1000000;
    display_window_t window = display_window_begin(0);
    display_frame_times_t frame = {.first_fragment_us = 900000, .assembled_us = 935000,
        .dequeued_us = 940000, .paint_start_us = 965000, .displayed_us = second};
    display_window_add_frame(&window, 2200, &frame);
    frame = (display_frame_times_t){.first_fragment_us = 2860000, .assembled_us = 2900000,
        .dequeued_us = 2925000, .paint_start_us = 2960000, .displayed_us = 3 * second};
    display_window_add_frame(&window, 4100, &frame);
    assert(window.frames == 2 && window.jpeg_bytes == 6300);
    assert(window.assembly_us == 75000 && window.queue_us == 30000);
    assert(window.decode_us == 60000 && window.paint_us == 75000);
    assert(display_window_max_gap(&window, 4 * second) == 2 * second);
    assert(display_window_max_gap(&window, 60 * second) == 57 * second);

    window = display_window_begin(60 * second);
    assert(window.frames == 0 && window.jpeg_bytes == 0);
    assert(!window.assembly_us && !window.queue_us && !window.decode_us && !window.paint_us);
    assert(display_window_max_gap(&window, 120 * second) == 60 * second);
    window = display_window_begin(120 * second);
    // A frame crossing the boundary belongs entirely to its display-completion window.
    frame = (display_frame_times_t){.first_fragment_us = 120 * second - 100,
        .assembled_us = 120 * second, .dequeued_us = 121 * second,
        .paint_start_us = 123 * second, .displayed_us = 124 * second};
    display_window_add_frame(&window, 1400, &frame);
    assert(display_window_max_gap(&window, 126 * second) == 4 * second);
    assert(window.frames == 1 && window.jpeg_bytes == 1400);
    assert(window.assembly_us == 100 && window.queue_us == second);
    assert(window.decode_us == 2 * second && window.paint_us == second);
    return 0;
}
