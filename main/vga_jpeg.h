#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { VGA_JPEG_WIDTH = 640, VGA_JPEG_HEIGHT = 480 };

static inline uint16_t vga_jpeg_be16(const uint8_t *bytes)
{
    return (uint16_t)((bytes[0] << 8) | bytes[1]);
}

// Check an OV2640 baseline JPEG's dimensions and scan boundaries without
// decoding its pixels. Skip entire segments so APP payloads cannot fake SOF0.
static inline bool vga_jpeg_header(const uint8_t *data, size_t length)
{
    if (!data || length < 4 || vga_jpeg_be16(data) != 0xffd8 ||
        vga_jpeg_be16(data + length - 2) != 0xffd9) return false;
    size_t end = length - 2, pos = 2;
    unsigned components = 0;
    while (pos < end) {
        if (data[pos++] != 0xff) return false;
        while (pos < end && data[pos] == 0xff) pos++;
        if (end - pos < 3) return false;
        uint8_t marker = data[pos++];
        size_t size = vga_jpeg_be16(data + pos);
        if (size < 2 || size > end - pos) return false;
        if (marker == 0xc0) { // SOF0, 8-bit baseline
            if (components || size < 11 || data[pos + 2] != 8 ||
                vga_jpeg_be16(data + pos + 3) != VGA_JPEG_HEIGHT ||
                vga_jpeg_be16(data + pos + 5) != VGA_JPEG_WIDTH) return false;
            components = data[pos + 7];
            if (size != 8 + 3 * components) return false;
        } else if (marker == 0xda) { // SOS, with at least one byte before EOI
            if (!components || size < 8 || pos + size >= end) return false;
            unsigned scan_components = data[pos + 2];
            return scan_components <= components && size == 6 + 2 * scan_components;
        } else if (marker != 0xc4 && marker != 0xdb && marker != 0xdd &&
                   marker != 0xfe && !(marker >= 0xe0 && marker <= 0xef)) {
            return false;
        }
        pos += size;
    }
    return false;
}
