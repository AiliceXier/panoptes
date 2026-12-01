#pragma once
#include "wire.h"

typedef struct {
    unsigned frames, bytes;
    int64_t tx_us, work_us;
} camera_quality_window_t;

// A larger OV2640 quality index produces a smaller JPEG.
static inline int camera_quality_next(camera_quality_window_t *window, int quality,
                                      size_t jpeg_bytes, bool sent, int64_t tx_us, int64_t work_us)
{
    enum { PERIOD = 8 };
    bool compress = jpeg_bytes > MAX_JPEG;
    bool improve = false;
    if (!compress) {
        if (!sent) return quality;
        window->frames++;
        window->bytes += (unsigned)jpeg_bytes;
        window->tx_us += tx_us;
        window->work_us += work_us;
        if (window->frames < PERIOD) return quality;
        // Waiting for the sensor doesn't indicate an overloaded transmitter.
        compress = window->bytes > PERIOD * 9000 || window->tx_us > PERIOD * 90000;
        improve = window->bytes < PERIOD * 5200 && window->work_us < PERIOD * 65000;
    }
    *window = (camera_quality_window_t){0};
    if (compress && quality < 42) return quality + 2;
    if (improve && quality > 20) return quality - 2;
    return quality;
}
