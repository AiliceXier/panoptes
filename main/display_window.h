#pragma once
#include <stdint.h>

typedef struct {
    int64_t first_fragment_us, assembled_us, dequeued_us, paint_start_us, displayed_us;
} display_frame_times_t;

typedef struct {
    int64_t start_us, last_frame_us, max_gap_us;
    int64_t assembly_us, queue_us, decode_us, paint_us;
    uint32_t frames, jpeg_bytes;
} display_window_t;

static inline display_window_t display_window_begin(int64_t now)
{
    // The left edge is the start of the first gap, including across a long outage.
    return (display_window_t){.start_us = now, .last_frame_us = now};
}

static inline int64_t display_window_max_gap(const display_window_t *window, int64_t now)
{
    int64_t gap = now - window->last_frame_us;
    return gap > window->max_gap_us ? gap : window->max_gap_us;
}

static inline void display_window_add_frame(display_window_t *window, uint16_t jpeg_bytes,
                                            const display_frame_times_t *times)
{
    window->max_gap_us = display_window_max_gap(window, times->displayed_us);
    window->last_frame_us = times->displayed_us;
    // Count all stages in the window where the LCD finished displaying this frame.
    window->assembly_us += times->assembled_us - times->first_fragment_us;
    window->queue_us += times->dequeued_us - times->assembled_us;
    window->decode_us += times->paint_start_us - times->dequeued_us;
    window->paint_us += times->displayed_us - times->paint_start_us;
    window->frames++;
    window->jpeg_bytes += jpeg_bytes;
}
