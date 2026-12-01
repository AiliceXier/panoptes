#pragma once
#include <stdint.h>

typedef struct {
    int64_t start_us, last_frame_us, max_gap_us;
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

static inline void display_window_add_frame(display_window_t *window, int64_t now,
                                           uint16_t jpeg_bytes)
{
    window->max_gap_us = display_window_max_gap(window, now);
    window->last_frame_us = now;
    window->frames++;
    window->jpeg_bytes += jpeg_bytes;
}
